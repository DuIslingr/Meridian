// SPDX-License-Identifier: GPL-3.0-or-later
// What the runtime takes from the computer: the program's folder and the language.
#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <cstdlib>
#include <string>

#include "nxrt/config.h"
#include "test_framework.h"

NXTEST_GROUP(host_facts)

NXTEST(program_folder_is_known) {
    const std::filesystem::path dir = nxrt::program_dir();
    REQUIRE(!dir.empty());
    CHECK(dir.is_absolute());
    CHECK(std::filesystem::is_directory(dir));
}

#ifndef _WIN32
NXTEST(language_from_the_environment) {
    const char* old = std::getenv("LC_ALL");
    const std::string saved = old ? old : "";
    const auto id = [](const char* name) {
        setenv("LC_ALL", name, 1);
        return static_cast<int>(GetUserDefaultUILanguage());
    };
    CHECK_EQ(id("en_US.UTF-8"), MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US));
    CHECK_EQ(id("C.UTF-8"), MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US));
    CHECK_EQ(id("en_AU.UTF-8"), MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_UK));
    CHECK_EQ(id("it_IT.UTF-8"), MAKELANGID(LANG_ITALIAN, 1));
    CHECK_EQ(id("ko_KR.UTF-8"), MAKELANGID(LANG_KOREAN, 1));
    CHECK_EQ(id("nl_BE@euro"), MAKELANGID(LANG_DUTCH, 1));
    CHECK_EQ(id("ru_RU"), MAKELANGID(LANG_RUSSIAN, 1));
    CHECK_EQ(id("zh_MO.UTF-8"), MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_MACAU));
    if (old) setenv("LC_ALL", saved.c_str(), 1);
    else unsetenv("LC_ALL");
}
#endif
