#include "GenOrcaSeed.hpp"

#include "libslic3r/AppConfig.hpp"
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

// Regular OrcaSlicer's settings file, beside GenOrca's data folder (%APPDATA%\OrcaSlicer on Windows).
fs::path orca_config_file() { return fs::path(data_dir()).parent_path() / "OrcaSlicer" / "OrcaSlicer.conf"; }

// OrcaSlicer.conf is JSON followed by a "# MD5 checksum" line.
nlohmann::json read_orca_config()
{
    boost::nowide::ifstream in(orca_config_file().string());
    if (!in)
        return {};
    std::stringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    const size_t end = text.rfind('}');
    if (end == std::string::npos)
        return {};
    text.resize(end + 1);
    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    return j.is_object() ? j : nlohmann::json{};
}

} // namespace

void import_orca_connections(AppConfig& app_config)
{
    try {
        nlohmann::json state = read_state();
        if (state.value("connections", false))
            return;
        const nlohmann::json orca = read_orca_config();
        int imported = 0;
        if (orca.contains("local_machines") && orca["local_machines"].is_object()) {
            const auto& known = app_config.get_local_machines();
            for (auto it = orca["local_machines"].begin(); it != orca["local_machines"].end(); ++it) {
                if (!it.value().is_object() || known.count(it.key()))
                    continue;
                const auto&    p = it.value();
                BBLocalMachine m;
                m.dev_id           = it.key();
                m.dev_name         = p.value("dev_name", std::string());
                m.dev_ip           = p.value("dev_ip", std::string());
                m.printer_type     = p.value("printer_type", std::string());
                m.printer_agent_id = p.value("printer_agent_id", std::string());
                m.access_code      = p.value("access_code", std::string());
                m.ca_file          = p.value("ca_file", std::string());
                app_config.update_local_machine(m);
                ++imported;
            }
        }
        // Per-printer values kept in plain sections, keyed by printer or by agent.
        for (const char* section : {"access_code", "user_access_code", "last_selected_machine", "ams_filament_ids"}) {
            if (!orca.contains(section) || !orca[section].is_object())
                continue;
            for (auto it = orca[section].begin(); it != orca[section].end(); ++it)
                if (it.value().is_string() && app_config.get(section, it.key()).empty())
                    app_config.set(section, it.key(), it.value().get<std::string>());
        }
        if (orca.contains("app") && orca["app"].is_object()) {
            const auto& app = orca["app"];
            for (const char* key : {"user_last_selected_machine", "use_printer_agents"}) {
                if (!app.contains(key) || !app_config.get(key).empty())
                    continue;
                if (app[key].is_string())
                    app_config.set(key, app[key].get<std::string>());
                else if (app[key].is_boolean())
                    app_config.set_bool(key, app[key].get<bool>());
            }
        }
        state["connections"] = true;
        write_state(state);
        BOOST_LOG_TRIVIAL(info) << "GenOrca: copied " << imported << " printer connections from OrcaSlicer";
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "GenOrca: copying printer connections from OrcaSlicer failed: " << ex.what();
    }
}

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
