#include "GenOrcaSeed.hpp"

#include "libslic3r/Utils.hpp"
#include "slic3r/plugin/PluginLoader.hpp"

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include <regex>
#include <sstream>
#include <string>

namespace Slic3r::GUI::genorca {

namespace fs = boost::filesystem;

namespace {

// Bump when the bundled presets change, so the new ones are added on the next start.
constexpr const char* PROFILE_SET = "1";

fs::path bundle_dir() { return fs::path(resources_dir()) / "genorca"; }
fs::path state_file() { return fs::path(data_dir()) / "genorca_seed.json"; }

nlohmann::json read_state()
{
    boost::nowide::ifstream in(state_file().string());
    if (!in)
        return nlohmann::json::object();
    nlohmann::json state = nlohmann::json::parse(in, nullptr, false);
    return state.is_object() ? state : nlohmann::json::object();
}

void write_state(const nlohmann::json& state)
{
    boost::nowide::ofstream out(state_file().string());
    out << state.dump(2);
}

// The version line of a plugin's PEP 723 header: version = "x.y.z"
std::string plugin_version(const fs::path& file)
{
    boost::nowide::ifstream in(file.string());
    std::string line;
    const std::regex version_line(R"(^#\s*version\s*=\s*\"([^\"]+)\")");
    for (int n = 0; n < 40 && std::getline(in, line); ++n) {
        std::smatch m;
        if (std::regex_search(line, m, version_line))
            return m[1].str();
    }
    return {};
}

void seed_plugins(nlohmann::json& state)
{
    const fs::path dir = bundle_dir() / "plugins";
    boost::system::error_code ec;
    if (!fs::is_directory(dir, ec))
        return;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path file = it->path();
        if (file.extension() != ".py")
            continue;
        const std::string key     = file.stem().string();
        const std::string version = plugin_version(file);
        if (state["plugins"].contains(key) && state["plugins"][key] == version)
            continue; // this version was installed before; if it was removed since, leave it removed
        std::string error;
        if (plugin_loader::install_plugin(file, std::string(), error)) {
            state["plugins"][key] = version;
            BOOST_LOG_TRIVIAL(info) << "GenOrca: installed bundled plugin " << key << " " << version;
        } else
            BOOST_LOG_TRIVIAL(error) << "GenOrca: could not install bundled plugin " << key << ": " << error;
    }
}

void seed_profiles(nlohmann::json& state)
{
    if (state.value("profiles", std::string()) == PROFILE_SET)
        return;
    const fs::path src = bundle_dir() / "profiles";
    const fs::path dst = fs::path(data_dir()) / "user" / "default";
    boost::system::error_code ec;
    if (!fs::is_directory(src, ec))
        return;
    int copied = 0;
    for (fs::recursive_directory_iterator it(src, ec), end; !ec && it != end; it.increment(ec)) {
        if (!fs::is_regular_file(it->path(), ec) || it->path().extension() != ".json")
            continue;
        const fs::path target = dst / fs::relative(it->path(), src, ec);
        if (ec || fs::exists(target, ec))
            continue;
        fs::create_directories(target.parent_path(), ec);
        fs::copy_file(it->path(), target, ec);
        if (!ec)
            ++copied;
    }
    state["profiles"] = PROFILE_SET;
    BOOST_LOG_TRIVIAL(info) << "GenOrca: added " << copied << " bundled presets";
}

} // namespace

void seed_bundled_content()
{
    try {
        nlohmann::json state = read_state();
        if (!state["plugins"].is_object())
            state["plugins"] = nlohmann::json::object();
        seed_profiles(state);
        seed_plugins(state);
        write_state(state);
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "GenOrca: seeding bundled content failed: " << ex.what();
    }
}

} // namespace Slic3r::GUI::genorca
