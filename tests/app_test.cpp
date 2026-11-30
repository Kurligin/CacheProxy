#include "cacheproxy/app.hpp"

#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>
#include <vector>

#include "cacheproxy/command_line.hpp"

namespace fs = std::filesystem;
using cacheproxy::CommandLine;
using cacheproxy::parseCommandLine;
using cacheproxy::UsageError;

namespace {

CommandLine parse(std::vector<std::string> args) {
    std::vector<char*> argv;
    static std::string prog = "cacheproxy";
    argv.push_back(prog.data());
    for (auto& a : args) {
        argv.push_back(a.data());
    }
    return parseCommandLine(static_cast<int>(argv.size()), argv.data());
}

// Временный каталог, удаляется в деструкторе.
class TempDir {
  public:
    TempDir() {
        std::string tmpl = (fs::temp_directory_path() / "cacheproxy-test-XXXXXX").string();
        if (mkdtemp(tmpl.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        path_ = tmpl;
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    fs::path write(const std::string& name, const std::string& content) const {
        const fs::path p = path_ / name;
        std::ofstream(p) << content;
        return p;
    }
    const fs::path& path() const { return path_; }

  private:
    fs::path path_;
};

struct RunResult {
    int code;
    std::string out;
    std::string err;
};

RunResult run(std::vector<std::string> args) {
    std::vector<char*> argv;
    static std::string prog = "cacheproxy";
    argv.push_back(prog.data());
    for (auto& a : args) {
        argv.push_back(a.data());
    }
    std::ostringstream out;
    std::ostringstream err;
    const int code = cacheproxy::runApp(static_cast<int>(argv.size()), argv.data(), out, err);
    return {code, out.str(), err.str()};
}

}  // namespace

TEST(CommandLine, Defaults) {
    const CommandLine cl = parse({});
    EXPECT_EQ(cl.configPath, "/etc/cacheproxy/proxy.conf");
    EXPECT_FALSE(cl.check);
    EXPECT_FALSE(cl.help);
    EXPECT_FALSE(cl.version);
}

TEST(CommandLine, ParsesOptions) {
    const CommandLine cl = parse({"--check", "-c", "/tmp/p.conf"});
    EXPECT_TRUE(cl.check);
    EXPECT_EQ(cl.configPath, "/tmp/p.conf");
    EXPECT_TRUE(parse({"--help"}).help);
    EXPECT_TRUE(parse({"-h"}).help);
    EXPECT_TRUE(parse({"--version"}).version);
}

TEST(CommandLine, RejectsBadArguments) {
    EXPECT_THROW(parse({"-c"}), UsageError);
    EXPECT_THROW(parse({"--bogus"}), UsageError);
    EXPECT_THROW(parse({"extra"}), UsageError);
    EXPECT_THROW(parse({"-c", ""}), UsageError);
}

TEST(App, HelpPrintsUsageAndExitsZero) {
    const RunResult r = run({"--help"});
    EXPECT_EQ(r.code, 0);
    EXPECT_NE(r.out.find("-c"), std::string::npos) << r.out;
    EXPECT_NE(r.out.find("--check"), std::string::npos) << r.out;
}

TEST(App, VersionExitsZero) {
    const RunResult r = run({"--version"});
    EXPECT_EQ(r.code, 0);
    EXPECT_EQ(r.out.rfind("cacheproxy ", 0), 0U) << r.out;
}

TEST(App, UsageErrorExitsOne) {
    const RunResult r = run({"--bogus"});
    EXPECT_EQ(r.code, 1);
    EXPECT_NE(r.err.find("--bogus"), std::string::npos) << r.err;
}

TEST(App, CheckSucceedsForValidFiles) {
    TempDir dir;
    const fs::path rules = dir.write("blacklist.txt", "# empty\n");
    const fs::path conf = dir.write("proxy.conf", "filter_rules = " + rules.string() + "\n");
    const RunResult r = run({"--check", "-c", conf.string()});
    EXPECT_EQ(r.code, 0) << r.err;
    EXPECT_TRUE(r.err.empty()) << r.err;
}

TEST(App, CheckFailsOnBadValueWithNameAndRange) {
    TempDir dir;
    const fs::path rules = dir.write("blacklist.txt", "");
    const fs::path conf =
        dir.write("proxy.conf", "filter_rules = " + rules.string() + "\nworker_threads = 5000\n");
    const RunResult r = run({"--check", "-c", conf.string()});
    EXPECT_EQ(r.code, 1);
    EXPECT_NE(r.err.find("worker_threads"), std::string::npos) << r.err;
    EXPECT_NE(r.err.find("4096"), std::string::npos) << r.err;
}

TEST(App, MissingConfigFileIsStartupError) {
    TempDir dir;
    const RunResult r = run({"--check", "-c", (dir.path() / "absent.conf").string()});
    EXPECT_EQ(r.code, 1);
    EXPECT_NE(r.err.find("absent.conf"), std::string::npos) << r.err;
}

TEST(App, MissingRulesFileIsStartupError) {
    // FR-5.1: отсутствие файла правил — ошибка запуска (код 1).
    TempDir dir;
    const fs::path conf =
        dir.write("proxy.conf", "filter_rules = " + (dir.path() / "absent.txt").string() + "\n");
    const RunResult r = run({"--check", "-c", conf.string()});
    EXPECT_EQ(r.code, 1);
    EXPECT_NE(r.err.find("absent.txt"), std::string::npos) << r.err;
}

TEST(App, RulesSyntaxErrorNamesFileAndLine) {
    // FR-4.1: синтаксическая ошибка в правилах — имя файла, номер строки, код 1.
    TempDir dir;
    const fs::path rules = dir.write("blacklist.txt", "domain ok.example.com\nblock bad.com\n");
    const fs::path conf = dir.write("proxy.conf", "filter_rules = " + rules.string() + "\n");
    const RunResult r = run({"--check", "-c", conf.string()});
    EXPECT_EQ(r.code, 1);
    EXPECT_NE(r.err.find("blacklist.txt:2"), std::string::npos) << r.err;
}

TEST(App, ShippedSamplesPassCheck) {
    TempDir dir;
    const fs::path conf =
        dir.write("proxy.conf", std::string("filter_rules = ") + CACHEPROXY_SOURCE_DIR +
                                    "/config/blacklist.txt\n");
    const RunResult r = run({"--check", "-c", conf.string()});
    EXPECT_EQ(r.code, 0) << r.err;
}

TEST(App, DirectoryInsteadOfFileIsError) {
    TempDir dir;
    RunResult r = run({"--check", "-c", dir.path().string()});
    EXPECT_EQ(r.code, 1);
    EXPECT_NE(r.err.find("directory"), std::string::npos) << r.err;

    const fs::path conf = dir.write("proxy.conf", "filter_rules = " + dir.path().string() + "\n");
    r = run({"--check", "-c", conf.string()});
    EXPECT_EQ(r.code, 1);
    EXPECT_NE(r.err.find("directory"), std::string::npos) << r.err;
}
