// SPDX-License-Identifier: MIT
// Installation state machine: activation, trial, rollback, crash safety.
#include "TestSupport.hpp"

#include "core/State.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace distributor;
using namespace distributor::core;

namespace {

InstallState base_state() {
    InstallState s;
    s.app_id = "com.example.test";
    s.os = "linux";
    s.arch = "x64";
    s.launcher = "app";
    s.entry = "app";
    s.current = "1.0.0";
    s.last_known_good = "1.0.0";
    return s;
}

Layout make_layout(const test::TempDir& dir, std::initializer_list<const char*> versions) {
    Layout l{dir.path()};
    for (const char* v : versions) std::filesystem::create_directories(l.version_dir(v));
    std::filesystem::create_directories(l.state_dir());
    return l;
}

}  // namespace

TEST_CASE("state serialisation round-trips and rejects unsafe values", "[core][state]") {
    auto s = base_state();
    s.pending = "1.1.0";
    s.trial = Trial{"1.0.0", 2, 3};
    s.blocked = {"0.9.0"};
    auto back = parse_state(serialize_state(s));
    REQUIRE(back);
    CHECK(back->pending == "1.1.0");
    CHECK(back->trial->attempts == 2);
    auto bad = s;
    bad.current = "../../etc";
    CHECK(parse_state(serialize_state(bad)).error().code == Errc::corrupt);
    bad = s;
    bad.launcher = "../x";
    CHECK(parse_state(serialize_state(bad)).error().code == Errc::corrupt);
    CHECK_FALSE(parse_state("{not json"));
}

TEST_CASE("activating a staged update starts a trial and keeps the fallback", "[core][state]") {
    test::TempDir dir;
    auto layout = make_layout(dir, {"1.0.0", "1.1.0"});
    auto s = base_state();
    s.pending = "1.1.0";
    REQUIRE(activate_pending(s, layout));
    CHECK(s.current == "1.1.0");
    CHECK(s.last_known_good == "1.0.0");
    REQUIRE(s.trial);
    CHECK_FALSE(s.pending);

    SECTION("healthy start ends the trial") {
        CHECK(mark_healthy(s, "1.1.0"));
        CHECK(s.last_known_good == "1.1.0");
        CHECK_FALSE(s.trial);
    }
    SECTION("repeated unhealthy launches roll back and block the version") {
        for (int i = 0; i < default_max_trial_attempts; ++i) {
            auto d = begin_launch(s, layout);
            REQUIRE(d);
            CHECK(d->in_trial);
            CHECK(d->version == "1.1.0");
        }
        auto d = begin_launch(s, layout);
        REQUIRE(d);
        CHECK(d->rolled_back);
        CHECK(d->version == "1.0.0");
        CHECK(s.blocked == std::vector<std::string>{"1.1.0"});
        CHECK_FALSE(s.trial);
    }
    SECTION("an immediate crash rolls back") {
        auto failed = rollback_trial(s, "exit code 3");
        REQUIRE(failed);
        CHECK(*failed == "1.1.0");
        CHECK(s.current == "1.0.0");
    }
    SECTION("a second update during a trial keeps the original fallback") {
        std::filesystem::create_directories(layout.version_dir("1.2.0"));
        s.pending = "1.2.0";
        REQUIRE(activate_pending(s, layout));
        CHECK(s.current == "1.2.0");
        CHECK(s.last_known_good == "1.0.0");  // 1.1.0 never proved healthy
    }
}

TEST_CASE("launch falls back when the current version directory vanished", "[core][state]") {
    test::TempDir dir;
    auto layout = make_layout(dir, {"1.0.0"});
    auto s = base_state();
    s.current = "1.1.0";  // directory missing (e.g. deleted by a cleaner)
    auto d = begin_launch(s, layout);
    REQUIRE(d);
    CHECK(d->rolled_back);
    CHECK(d->version == "1.0.0");
}

TEST_CASE("a missing staged directory is not activated", "[core][state]") {
    test::TempDir dir;
    auto layout = make_layout(dir, {"1.0.0"});
    auto s = base_state();
    s.pending = "1.1.0";
    CHECK(activate_pending(s, layout).error().code == Errc::corrupt);
    CHECK(s.current == "1.0.0");
    CHECK_FALSE(s.pending);
}

TEST_CASE("garbage collection keeps current, fallback and pending", "[core][state]") {
    test::TempDir dir;
    auto layout = make_layout(dir, {"0.9.0", "1.0.0", "1.1.0", "1.2.0"});
    std::filesystem::create_directories(layout.versions_dir() / ".1.3.0.abc.staging");
    auto s = base_state();
    s.current = "1.1.0";
    s.pending = "1.2.0";
    collect_garbage(s, layout);
    CHECK_FALSE(std::filesystem::exists(layout.version_dir("0.9.0")));
    CHECK(std::filesystem::exists(layout.version_dir("1.0.0")));
    CHECK(std::filesystem::exists(layout.version_dir("1.1.0")));
    CHECK(std::filesystem::exists(layout.version_dir("1.2.0")));
    CHECK_FALSE(std::filesystem::exists(layout.versions_dir() / ".1.3.0.abc.staging"));
}

TEST_CASE("state lock serialises writers", "[core][state]") {
    test::TempDir dir;
    auto layout = make_layout(dir, {"1.0.0"});
    auto first = lock_state(layout);
    REQUIRE(first);
    auto second = lock_state(layout, std::chrono::milliseconds(100));
    REQUIRE_FALSE(second);
    CHECK(second.error().code == Errc::busy);
}
