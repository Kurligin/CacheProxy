#include "cacheproxy/url_filter.hpp"

#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

#include "cacheproxy/url.hpp"

using cacheproxy::FilterError;
using cacheproxy::HostPort;
using cacheproxy::RuleSet;
using cacheproxy::RuleType;
using cacheproxy::Url;
using cacheproxy::UrlFilter;

namespace {

Url url(const char* text) {
    auto u = Url::parse(text);
    if (!u) {
        throw std::invalid_argument(std::string("bad test url: ") + text);
    }
    return *u;
}

HostPort hp(const char* host, uint16_t port) { return HostPort{host, port}; }

std::string parseError(const std::string& text) {
    try {
        (void)RuleSet::parse(text, "blacklist.txt");
    } catch (const FilterError& e) {
        return e.what();
    }
    return {};
}

// Образец правил из SRS, раздел 3.9.
const char* kSrsRules = R"(# /etc/cacheproxy/blacklist.txt — правила: <тип> <шаблон>
domain  ads.example.com             # домен и все поддомены, HTTP и HTTPS
exact   http://site.ru/forbidden.html
prefix  http://files.example.org/private/
regex   ^http://[^/]+/.*\.(exe|msi)$  # синтаксис PCRE2
)";

}  // namespace

TEST(RuleSet, ParsesSrsSample) {
    const RuleSet rs = RuleSet::parse(kSrsRules, "blacklist.txt");
    ASSERT_EQ(rs.size(), 4U);
}

TEST(RuleSet, EmptyAndCommentOnlyFiles) {
    EXPECT_EQ(RuleSet::parse("", "b").size(), 0U);
    EXPECT_EQ(RuleSet::parse("# only comments\n\n   \n\t# indented\n", "b").size(), 0U);
}

TEST(RuleSet, SyntaxErrorsNameFileAndLine) {
    // FR-4.1: при синтаксической ошибке — имя файла и номер строки.
    struct Case {
        const char* text;
        const char* expect;
    };
    for (const Case& c : {
             Case{"\n\nblock ads.example.com", "blacklist.txt:3"},
             Case{"domain", "blacklist.txt:1"},
             Case{"domain a.com b.com", "blacklist.txt:1"},
             Case{"domain bad_domain!", "blacklist.txt:1"},
             Case{"domain -", "blacklist.txt:1"},
             Case{"exact site.ru/page", "blacklist.txt:1"},
             Case{"prefix ftp://x/", "blacklist.txt:1"},
             Case{"# c\nregex ^http://(unclosed", "blacklist.txt:2"},
             Case{"DOMAIN ads.example.com", "blacklist.txt:1"},
         }) {
        const std::string e = parseError(c.text);
        EXPECT_NE(e.find(c.expect), std::string::npos) << c.text << " -> " << e;
    }
}

TEST(RuleSet, RegexErrorMentionsPcreMessage) {
    const std::string e = parseError("regex a(b");
    EXPECT_NE(e.find("regex"), std::string::npos) << e;
    EXPECT_NE(e.find("blacklist.txt:1"), std::string::npos) << e;
}

TEST(RuleSet, HashInsidePatternIsNotComment) {
    // Комментарий начинается с '#' только после пробела: шаблон пробелов не содержит.
    const RuleSet rs = RuleSet::parse("regex ^http://h/[#]x$   # comment", "b");
    EXPECT_EQ(rs.size(), 1U);
    // Для exact такой шаблон — URL с фрагментом, это ошибка.
    EXPECT_NE(parseError("exact http://h/a#b").find("blacklist.txt:1"), std::string::npos);
}

TEST(UrlFilter, ExactMatchesNormalizedUrlOnly) {
    const RuleSet rs = RuleSet::parse("exact http://Site.ru:80/forbidden.html", "b");
    EXPECT_TRUE(rs.match(url("http://site.ru/forbidden.html")).has_value());
    EXPECT_TRUE(rs.match(url("HTTP://SITE.RU.:80/forbidden.html")).has_value());
    EXPECT_TRUE(rs.match(url("http://site.ru/%66orbidden.html")).has_value());
    EXPECT_FALSE(rs.match(url("http://site.ru/forbidden.html?x")).has_value());
    EXPECT_FALSE(rs.match(url("http://site.ru/Forbidden.html")).has_value());
}

TEST(UrlFilter, DomainMatchesSubdomainsNotSuffixes) {
    const RuleSet rs = RuleSet::parse("domain Ads.Example.com.", "b");
    EXPECT_TRUE(rs.match(url("http://ads.example.com/")).has_value());
    EXPECT_TRUE(rs.match(url("http://x.y.ADS.example.com:8080/z")).has_value());
    EXPECT_FALSE(rs.match(url("http://badads.example.com/")).has_value());
    EXPECT_FALSE(rs.match(url("http://example.com/")).has_value());
    EXPECT_FALSE(rs.match(url("http://ads.example.com.evil.org/")).has_value());
}

TEST(UrlFilter, PrefixMatches) {
    const RuleSet rs = RuleSet::parse("prefix http://files.example.org/private/", "b");
    EXPECT_TRUE(rs.match(url("http://files.example.org/private/a.zip")).has_value());
    EXPECT_TRUE(rs.match(url("http://FILES.example.org:80/private/")).has_value());
    EXPECT_FALSE(rs.match(url("http://files.example.org/public/")).has_value());
    EXPECT_FALSE(rs.match(url("http://files.example.org/private")).has_value());
}

TEST(UrlFilter, RegexMatchesNormalizedUrl) {
    const RuleSet rs = RuleSet::parse(R"(regex ^http://[^/]+/.*\.(exe|msi)$)", "b");
    EXPECT_TRUE(rs.match(url("http://h.com/dl/setup.exe")).has_value());
    EXPECT_TRUE(rs.match(url("http://H.COM:80/a.msi")).has_value());
    EXPECT_FALSE(rs.match(url("http://h.com/a.exe.txt")).has_value());
    EXPECT_FALSE(rs.match(url("https://h.com/a.exe")).has_value());
}

TEST(UrlFilter, MatchReturnsRuleWithLine) {
    const RuleSet rs = RuleSet::parse(kSrsRules, "b");
    const auto r = rs.match(url("http://cdn.ads.example.com/banner.png"));
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->type, RuleType::Domain);
    EXPECT_EQ(r->pattern, "ads.example.com");
    EXPECT_EQ(r->line, 2U);
    EXPECT_FALSE(rs.match(url("http://example.org/index.html")).has_value());
}

TEST(UrlFilter, ConnectUsesDomainAndRegexOnly) {
    // FR-4.1: для CONNECT domain сравнивается с host, regex — с host:port,
    // exact и prefix не применяются.
    const RuleSet rs = RuleSet::parse(
        "domain ads.example.com\n"
        "regex ^10\\.0\\.0\\.5:443$\n"
        "exact http://site.ru/\n"
        "prefix http://files.example.org/\n",
        "b");
    EXPECT_TRUE(rs.matchConnect(hp("ads.example.com", 443)).has_value());
    EXPECT_TRUE(rs.matchConnect(hp("www.ads.example.com", 8443)).has_value());
    EXPECT_TRUE(rs.matchConnect(hp("10.0.0.5", 443)).has_value());
    EXPECT_FALSE(rs.matchConnect(hp("10.0.0.5", 8443)).has_value());
    EXPECT_FALSE(rs.matchConnect(hp("site.ru", 443)).has_value());
    EXPECT_FALSE(rs.matchConnect(hp("files.example.org", 443)).has_value());
}

TEST(UrlFilter, ThousandMixedRules) {
    std::string text;
    for (int i = 0; i < 250; ++i) {
        const std::string n = std::to_string(i);
        text += "domain d" + n + ".example.com\n";
        text += "exact http://e" + n + ".example.com/page\n";
        text += "prefix http://p" + n + ".example.com/dir/\n";
        text += "regex ^http://r" + n + "\\.example\\.com/.*\\.bin$\n";
    }
    const RuleSet rs = RuleSet::parse(text, "b");
    EXPECT_EQ(rs.size(), 1000U);
    EXPECT_TRUE(rs.match(url("http://x.d17.example.com/")).has_value());
    EXPECT_TRUE(rs.match(url("http://e249.example.com/page")).has_value());
    EXPECT_TRUE(rs.match(url("http://p0.example.com/dir/x")).has_value());
    EXPECT_TRUE(rs.match(url("http://r100.example.com/a/b.bin")).has_value());
    EXPECT_FALSE(rs.match(url("http://r100.example.com/a/b.bin2")).has_value());
    EXPECT_FALSE(rs.match(url("http://allowed.example.com/")).has_value());
}

TEST(UrlFilter, LoadReplacesRulesAndMatchIsThreadSafe) {
    UrlFilter filter;
    EXPECT_FALSE(filter.match(url("http://ads.example.com/")).has_value());
    filter.replace(RuleSet::parse(kSrsRules, "b"));

    std::vector<int> hits(8, 0);
    std::vector<std::thread> threads;
    threads.reserve(hits.size());
    for (int& h : hits) {
        threads.emplace_back([&filter, &h] {
            for (int i = 0; i < 500; ++i) {
                if (filter.match(url("http://x.ads.example.com/a.exe"))) {
                    ++h;
                }
                if (filter.match(url("http://ok.example.org/a.exe.txt"))) {
                    h += 1000;
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    for (const int h : hits) {
        EXPECT_EQ(h, 500);
    }
}
