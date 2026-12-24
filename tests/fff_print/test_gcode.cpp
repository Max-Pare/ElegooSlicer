#include <catch2/catch_all.hpp>

#include <chrono>
#include <memory>

#include "libslic3r/GCode.hpp"
#include "libslic3r/GCode/PostProcessor.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/cstdlib.hpp>

using namespace Slic3r;

SCENARIO("Origin manipulation", "[GCode]") {
	Slic3r::GCode gcodegen;
	WHEN("set_origin to (10,0)") {
    	gcodegen.set_origin(Vec2d(10,0));
    	REQUIRE(gcodegen.origin() == Vec2d(10, 0));
    }
	WHEN("set_origin to (10,0) and translate by (5, 5)") {
		gcodegen.set_origin(Vec2d(10,0));
		gcodegen.set_origin(gcodegen.origin() + Vec2d(5, 5));
		THEN("origin returns reference to point") {
    		REQUIRE(gcodegen.origin() == Vec2d(15,5));
    	}
    }
}

#ifndef _WIN32
TEST_CASE("Post-processing scripts", "[GCode][PostProcessor]") {
	namespace fs = boost::filesystem;

	// The path needs quoting.
	const fs::path dir = fs::temp_directory_path() / fs::unique_path("it's a post-process test %%%%-%%%%");
	fs::create_directories(dir);
	const fs::path gcode = dir / "a b.gcode";
	save_string_file(gcode, "G28\n");

	const char *old_shell_ptr = boost::nowide::getenv("SHELL");
	const std::string old_shell = old_shell_ptr ? old_shell_ptr : "";
	boost::nowide::setenv("SHELL", "/bin/sh", 1);

	const auto run = [&gcode](const std::string &script) {
		DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
		config.set_key_value("post_process", new ConfigOptionStrings({ script }));
		std::string path = gcode.string();
		return run_post_process_scripts(path, config);
	};
	const auto error_of = [&run](const std::string &script) {
		try {
			run(script);
		} catch (const std::exception &ex) {
			return std::string(ex.what());
		}
		return std::string();
	};
	const auto content = [&gcode]() {
		std::string text;
		load_string_file(gcode, text);
		return text;
	};

	SECTION("get the G-code file and the environment") {
		REQUIRE(run("sh -c 'echo \"; host $SLIC3R_PP_HOST\" >> \"$0\"'"));
		REQUIRE(content() == "G28\n; host File\n");
	}
	SECTION("report their exit code and their error output") {
		const std::string error = error_of("sh -c 'echo first >&2; echo last >&2; exit 3'");
		REQUIRE_THAT(error, Catch::Matchers::ContainsSubstring("Error code: 3"));
		REQUIRE_THAT(error, Catch::Matchers::ContainsSubstring("first\nlast\n"));
	}
	SECTION("may print more errors than a pipe holds") {
		const std::string error = error_of("sh -c 'i=0; while [ $i -lt 5000 ]; do echo 0123456789012345678901234567890 >&2; i=$((i+1)); done; exit 1'");
		REQUIRE(error.size() > 5000 * 32);
	}
	SECTION("may leave a process running in the background") {
		const auto start = std::chrono::steady_clock::now();
		REQUIRE(run("sh -c 'sleep 20 & echo done >> \"$0\"'"));
		REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
		REQUIRE(content() == "G28\ndone\n");
	}
	SECTION("fail if the shell does not exist") {
		boost::nowide::setenv("SHELL", "/does/not/exist", 1);
		REQUIRE_FALSE(error_of("true").empty());
	}

	if (old_shell_ptr)
		boost::nowide::setenv("SHELL", old_shell.c_str(), 1);
	else
		boost::nowide::unsetenv("SHELL");
	boost::system::error_code ec;
	fs::remove_all(dir, ec);
}
#endif
