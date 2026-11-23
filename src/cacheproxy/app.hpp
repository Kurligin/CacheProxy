#pragma once

#include <ostream>

namespace cacheproxy {

// Коды завершения процесса (FR-5.3).
inline constexpr int kExitOk = 0;
inline constexpr int kExitConfigError = 1;
inline constexpr int kExitFailure = 3;

// Точка входа приложения без глобального состояния: разбирает аргументы, загружает и
// проверяет конфигурацию. Вывод — в переданные потоки (для тестов). Возвращает код завершения.
int runApp(int argc, char** argv, std::ostream& out, std::ostream& err);

}  // namespace cacheproxy
