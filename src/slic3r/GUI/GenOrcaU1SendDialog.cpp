#include "GenOrcaU1SendDialog.hpp"

#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "format.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/Http.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include <wx/busycursor.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/stattext.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <sstream>

namespace Slic3r {
namespace GUI {

namespace {

constexpr int TOOLHEADS = 4; // PHYSICAL_EXTRUDER_NUM in the U1 firmware

const char* CFG_BED_LEVEL  = "genorca_u1_bed_level";
const char* CFG_FLOW       = "genorca_u1_flow_calibrate";
const char* CFG_TIME_LAPSE = "genorca_u1_time_lapse";

// "#RRGGBB" from "#RRGGBB", "#RRGGBBAA", "RRGGBBAA" or "RRGGBB"; empty when it is not a colour.
std::string normalize_color(std::string c)
{
    if (!c.empty() && c[0] == '#')
        c.erase(0, 1);
    if (c.size() < 6)
        return {};
    for (size_t i = 0; i < 6; ++i)
        if (!std::isxdigit(static_cast<unsigned char>(c[i])))
            return {};
    return "#" + boost::to_upper_copy(c.substr(0, 6));
}

double color_distance(const std::string& a, const std::string& b)
{
    if (a.size() != 7 || b.size() != 7)
        return 1e9;
    double d = 0;
    for (int i = 0; i < 3; ++i) {
        const long x = std::strtol(a.substr(1 + 2 * i, 2).c_str(), nullptr, 16);
        const long y = std::strtol(b.substr(1 + 2 * i, 2).c_str(), nullptr, 16);
        d += double(x - y) * double(x - y);
    }
    return d;
}

// Materials that print with the same settings count as one, so PLA Matte on a PLA head is fine.
std::string material_family(const std::string& type)
{
    const std::string t = boost::to_upper_copy(type);
    for (const char* f : {"PETG", "PCTG", "ASA", "ABS", "TPU", "PLA", "PVA", "PC", "PA", "PET", "HIPS"})
        if (boost::starts_with(t, f))
            return boost::starts_with(t, "PCTG") ? "PETG" : f;
    return t;
}

wxColour to_wx(const std::string& c)
{
    wxColour w;
    if (c.size() == 7)
        w.Set(wxString::FromUTF8(c));
    return w.IsOk() ? w : wxColour(200, 200, 200);
}

} // namespace

U1PrintHostSendDialog::U1PrintHostSendDialog(const boost::filesystem::path& path,
                                             PrintHostPostUploadActions     post_actions,
                                             const wxArrayString&           groups,
                                             const wxArrayString&           storage_paths,
                                             const wxArrayString&           storage_names,
                                             bool                           switch_to_device_tab,
                                             std::string                    host,
                                             std::vector<FilamentInfo>      filaments)
    : PrintHostSendDialog(path, post_actions, groups, storage_paths, storage_names, switch_to_device_tab)
    , m_host(std::move(host))
    , m_filaments(std::move(filaments))
    , m_heads(TOOLHEADS)
{
    for (auto& f : m_filaments)
        f.color = normalize_color(f.color);
}

bool U1PrintHostSendDialog::is_u1(const DynamicPrintConfig& printer_config)
{
    const auto* model = printer_config.option<ConfigOptionString>("printer_model");
    const auto* host  = printer_config.option<ConfigOptionEnum<PrintHostType>>("host_type");
    const auto* addr  = printer_config.option<ConfigOptionString>("print_host");
    return model != nullptr && boost::icontains(model->value, "Snapmaker U1") && host != nullptr &&
           (host->value == htOctoPrint || host->value == htMoonraker) && addr != nullptr && !addr->value.empty();
}

std::string U1PrintHostSendDialog::url(const std::string& path) const
{
    std::string base = m_host;
    if (!boost::starts_with(base, "http://") && !boost::starts_with(base, "https://"))
        base = "http://" + base;
    while (!base.empty() && base.back() == '/')
        base.pop_back();
    return base + path;
}

bool U1PrintHostSendDialog::read_printer()
{
    bool        ok = false;
    std::string body_ok;
    Http::get(url("/printer/objects/query?print_stats=state&print_task_config=filament_type,filament_color_rgba,"
                  "filament_exist,auto_bed_leveling,flow_calibrate,time_lapse_camera"))
        .timeout_connect(3)
        .timeout_max(6)
        .on_complete([&](std::string body, unsigned) { body_ok = std::move(body); ok = true; })
        .on_error([&](std::string, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(warning) << "GenOrca U1: could not read the printer: " << error << " (" << status << ")";
        })
        .perform_sync();
    if (!ok)
        return false;

    try {
        const auto status = nlohmann::json::parse(body_ok).at("result").at("status");
        if (status.contains("print_stats") && status["print_stats"].contains("state"))
            m_printer_state = status["print_stats"]["state"].get<std::string>();
        const auto& cfg = status.value("print_task_config", nlohmann::json::object());
        const auto  types  = cfg.value("filament_type", nlohmann::json::array());
        const auto  colors = cfg.value("filament_color_rgba", nlohmann::json::array());
        const auto  exists = cfg.value("filament_exist", nlohmann::json::array());
        for (int t = 0; t < TOOLHEADS; ++t) {
            Toolhead& h = m_heads[t];
            h.type      = t < int(types.size()) && types[t].is_string() ? types[t].get<std::string>() : "";
            if (boost::iequals(h.type, "NONE"))
                h.type.clear();
            h.color  = t < int(colors.size()) && colors[t].is_string() ? normalize_color(colors[t].get<std::string>()) : "";
            h.loaded = (t < int(exists.size()) ? exists[t].is_boolean() ? exists[t].get<bool>() : exists[t].is_number() && exists[t].get<int>() != 0
                                               : !h.type.empty()) &&
                       !h.type.empty();
        }
        auto flag = [&](const char* key, bool& out) {
            if (cfg.contains(key) && (cfg[key].is_boolean() || cfg[key].is_number()))
                out = cfg[key].is_boolean() ? cfg[key].get<bool>() : cfg[key].get<int>() != 0;
        };
        flag("auto_bed_leveling", m_bed_level);
        flag("flow_calibrate", m_flow_calibrate);
        flag("time_lapse_camera", m_time_lapse);
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "GenOrca U1: unexpected printer reply: " << ex.what();
        return false;
    }
    return true;
}

// Each filament goes to a loaded toolhead of the same material, the closest colour first, with each toolhead
// used once while there are enough; otherwise to the toolhead of its own number, as Snapmaker's slicer does.
void U1PrintHostSendDialog::auto_map()
{
    m_map.assign(m_filaments.size(), 0);
    std::set<int> taken;
    for (size_t i = 0; i < m_filaments.size(); ++i) {
        const auto& f    = m_filaments[i];
        int         best = -1;
        double      best_score = std::numeric_limits<double>::max();
        for (int t = 0; t < TOOLHEADS; ++t) {
            const Toolhead& h = m_heads[t];
            if (!h.loaded)
                continue;
            double score = color_distance(f.color, h.color);
            if (material_family(f.type) != material_family(h.type))
                score += 1e7; // another material only when nothing matches
            if (taken.count(t))
                score += 1e8; // share a toolhead only when there are more filaments than heads
            if (score < best_score) {
                best_score = score;
                best       = t;
            }
        }
        if (best < 0)
            best = std::clamp(f.id, 0, TOOLHEADS - 1);
        m_map[i] = best;
        taken.insert(best);
    }
}

wxString U1PrintHostSendDialog::toolhead_label(int t) const
{
    const Toolhead& h = m_heads[t];
    if (!m_printer_read)
        return format_wxstr(_L("Toolhead %1%"), t + 1);
    if (!h.loaded)
        return format_wxstr(_L("Toolhead %1% (empty)"), t + 1);
    return format_wxstr(_L("Toolhead %1% (%2% %3%)"), t + 1, h.type, h.color);
}

void U1PrintHostSendDialog::init()
{
    PrintHostSendDialog::init();

    const AppConfig* app_config = wxGetApp().app_config;
    {
        wxBusyCursor wait;
        m_printer_read = read_printer();
    }
    // Your last choice wins over what the printer last used.
    auto recent = [&](const char* key, bool& out) {
        const std::string v = app_config->get("recent", key);
        if (!v.empty())
            out = v == "1";
    };
    recent(CFG_BED_LEVEL, m_bed_level);
    recent(CFG_FLOW, m_flow_calibrate);
    recent(CFG_TIME_LAPSE, m_time_lapse);
    auto_map();

    const int em  = wxGetApp().em_unit();
    auto*     box = new wxBoxSizer(wxVERTICAL);

    auto* title = new wxStaticText(this, wxID_ANY, _L("Snapmaker U1 print options"));
    title->SetFont(title->GetFont().Bold());
    box->Add(title, 0, wxBOTTOM, em / 2);

    if (!m_printer_read) {
        auto* note = new wxStaticText(this, wxID_ANY,
                                      _L("Could not read the toolheads from the printer, so the filaments are matched by number."));
        note->Wrap(40 * em);
        box->Add(note, 0, wxBOTTOM, em / 2);
    }

    wxArrayString heads;
    for (int t = 0; t < TOOLHEADS; ++t)
        heads.Add(toolhead_label(t));

    auto* grid = new wxFlexGridSizer(3, em / 2, em);
    grid->AddGrowableCol(2);
    for (size_t i = 0; i < m_filaments.size(); ++i) {
        const auto& f      = m_filaments[i];
        auto*       swatch = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(2 * em, 2 * em));
        swatch->SetBackgroundColour(to_wx(f.color));
        grid->Add(swatch, 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(new wxStaticText(this, wxID_ANY, format_wxstr(_L("Filament %1% (%2%)"), f.id + 1, f.type)), 0, wxALIGN_CENTER_VERTICAL);
        auto* choice = new wxChoice(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, heads);
        choice->SetSelection(m_map[i]);
        choice->Bind(wxEVT_CHOICE, [this, i](wxCommandEvent& e) {
            m_map[i] = e.GetSelection();
            update_warning();
        });
        m_choices.push_back(choice);
        grid->Add(choice, 1, wxEXPAND);
    }
    box->Add(grid, 0, wxEXPAND | wxBOTTOM, em);

    auto add_check = [&](const wxString& label, bool value) {
        auto* cb = new wxCheckBox(this, wxID_ANY, label);
        cb->SetValue(value);
        box->Add(cb, 0, wxBOTTOM, em / 3);
        return cb;
    };
    m_cb_bed_level  = add_check(_L("Auto leveling"), m_bed_level);
    m_cb_flow       = add_check(_L("Flow calibration"), m_flow_calibrate);
    m_cb_time_lapse = add_check(_L("Time-lapse"), m_time_lapse);

    m_warning = new wxStaticText(this, wxID_ANY, wxEmptyString);
    m_warning->SetForegroundColour(wxColour(0xE0, 0x7B, 0x00));
    box->Add(m_warning, 0, wxTOP, em / 2);

    auto* hint = new wxStaticText(this, wxID_ANY, _L("These options are sent to the printer when you press Upload and Print."));
    hint->Wrap(40 * em);
    box->Add(hint, 0, wxTOP, em / 2);

    content_sizer->AddSpacer(em);
    content_sizer->Add(box, 0, wxEXPAND);
    update_warning();
    Layout();
    Fit();
    CenterOnParent();
}

void U1PrintHostSendDialog::update_warning()
{
    if (m_warning == nullptr)
        return;
    wxString text;
    if (m_printer_state == "printing" || m_printer_state == "paused")
        text = _L("The printer is busy with another print.");
    else if (m_printer_read)
        for (size_t i = 0; i < m_filaments.size() && text.empty(); ++i) {
            const Toolhead& h = m_heads[m_map[i]];
            if (!h.loaded)
                text = format_wxstr(_L("Filament %1% goes to toolhead %2%, which has no filament loaded."), m_filaments[i].id + 1, m_map[i] + 1);
            else if (material_family(h.type) != material_family(m_filaments[i].type))
                text = format_wxstr(_L("Filament %1% is %2%, but toolhead %3% has %4% loaded."), m_filaments[i].id + 1,
                                    m_filaments[i].type, m_map[i] + 1, h.type);
        }
    m_warning->SetLabel(text);
    m_warning->Wrap(40 * wxGetApp().em_unit());
    Layout();
}

std::string U1PrintHostSendDialog::build_script() const
{
    std::ostringstream s;
    std::vector<int>   used;
    for (size_t i = 0; i < m_filaments.size(); ++i) {
        s << "SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=" << m_filaments[i].id << " MAP_EXTRUDER=" << m_map[i] << "\n";
        if (std::find(used.begin(), used.end(), m_map[i]) == used.end())
            used.push_back(m_map[i]);
    }
    auto list = [](const std::vector<int>& v) {
        std::ostringstream o;
        for (size_t i = 0; i < v.size(); ++i)
            o << (i ? "," : "") << v[i];
        return o.str();
    };
    if (!used.empty())
        s << "SET_PRINT_USED_EXTRUDERS EXTRUDERS=" << list(used) << "\n";
    s << "SET_PRINT_PREFERENCES BED_LEVEL=" << (m_bed_level ? 1 : 0);
    // The printer refuses an empty toolhead list, so flow calibration needs at least one.
    if (m_flow_calibrate && !used.empty())
        s << " FLOW_CALIBRATE=1 FLOW_CALIBRATE_EXTRUDERS=" << list(used);
    else
        s << " FLOW_CALIBRATE=0";
    s << " TIME_LAPSE_CAMERA=" << (m_time_lapse ? 1 : 0);
    return s.str();
}

bool U1PrintHostSendDialog::send_script(const std::string& script, std::string& error) const
{
    bool ok = false;
    Http::post(url("/printer/gcode/script"))
        .header("Content-Type", "application/json")
        .set_post_body(nlohmann::json{{"script", script}}.dump())
        .timeout_connect(5)
        .timeout_max(60)
        .on_complete([&](std::string, unsigned) { ok = true; })
        .on_error([&](std::string body, std::string err, unsigned status) {
            error = err;
            try {
                error = nlohmann::json::parse(body).at("error").at("message").get<std::string>();
            } catch (...) {
            }
            BOOST_LOG_TRIVIAL(error) << "GenOrca U1: print options refused (" << status << "): " << error;
        })
        .perform_sync();
    return ok;
}

void U1PrintHostSendDialog::EndModal(int ret)
{
    if (ret == wxID_OK && m_cb_bed_level != nullptr) {
        m_bed_level      = m_cb_bed_level->GetValue();
        m_flow_calibrate = m_cb_flow->GetValue();
        m_time_lapse     = m_cb_time_lapse->GetValue();
        AppConfig* app_config = wxGetApp().app_config;
        app_config->set("recent", CFG_BED_LEVEL, m_bed_level ? "1" : "0");
        app_config->set("recent", CFG_FLOW, m_flow_calibrate ? "1" : "0");
        app_config->set("recent", CFG_TIME_LAPSE, m_time_lapse ? "1" : "0");

        if (post_action() == PrintHostPostUploadAction::StartPrint) {
            const std::string script = build_script();
            BOOST_LOG_TRIVIAL(info) << "GenOrca U1: sending print options:\n" << script;
            std::string error;
            bool        sent;
            {
                wxBusyCursor wait;
                sent = send_script(script, error);
            }
            if (!sent) {
                MessageDialog dlg(this,
                                  format_wxstr(_L("The printer did not take the print options: %1%\n\nUpload and print anyway, with the "
                                                  "options the printer already has?"),
                                               error),
                                  _L("Snapmaker U1 print options"), wxYES_NO | wxICON_WARNING);
                if (dlg.ShowModal() != wxID_YES)
                    return; // stay in the dialog
            }
        }
    }
    PrintHostSendDialog::EndModal(ret);
}

} // namespace GUI
} // namespace Slic3r
