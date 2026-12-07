// SPDX-License-Identifier: Apache-2.0
// SWA tests: indicator scripting and build service. Synthetic fixtures only (P21).
#include "test_support.hpp"


TEST_CASE("compiler output parsers (GCC/Clang and MSVC)", "[scripting]") {
    auto p = scripting::parse_compiler_output(
        "C:/x/study.hpp:12:5: error: 'foo' was not declared in this scope\n"
        "study.hpp(7,3): error C2065: 'bar': undeclared identifier\n"
        "/home/u/s/study.hpp:3:1: warning: unused variable 'x'\n");
    REQUIRE(p.size() == 3);
    CHECK(p[0].line == 12);
    CHECK(p[0].column == 5);
    CHECK(p[0].severity == "error");
    CHECK(p[1].line == 7);
    CHECK(p[1].message.contains("undeclared"));
    CHECK(p[2].severity == "warning");
}


TEST_CASE("without a toolchain, built-in indicators use the modules shipped with the app", "[scripting]") {
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());
    const QString shipped = tmp.path() + "/plugins";
    QDir().mkpath(shipped);
    QDir().mkpath(tmp.path() + "/src/swa_sma");
    QFile f(shipped + "/swa_sma.ntfplugin" SWA_TEST_MODULE_SUFFIX);
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write("stand-in");
    f.close();
    scripting::BuildService builds(tmp.path() + "/sdk", tmp.path() + "/builds");
    builds.set_toolchain({});  // no compiler on this PC
    builds.set_prebuilt_dir(shipped);
    QVector<scripting::BuildResult> results;
    QObject::connect(&builds, &scripting::BuildService::finished, [&](const scripting::BuildResult& r) { results.push_back(r); });
    scripting::ScriptInfo builtin{"swa.sma", "SMA", 1, tmp.path() + "/src/swa_sma", "swa_sma", true};
    scripting::ScriptInfo user_script{"user.mine", "Mine", 1, tmp.path() + "/src/mine", "user_mine", false};
    builds.build(builtin);
    builds.build(user_script);
    REQUIRE(results.size() == 2);
    CHECK(results[0].ok);
    CHECK(results[0].module_path == shipped + "/swa_sma.ntfplugin" SWA_TEST_MODULE_SUFFIX);
    CHECK(!results[1].ok);  // user scripts still need a compiler
    CHECK(results[1].log.contains("No C++ toolchain"));
}
