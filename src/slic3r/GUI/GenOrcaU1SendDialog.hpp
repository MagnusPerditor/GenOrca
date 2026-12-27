#pragma once

#include "PrintHostDialogs.hpp"

#include "libslic3r/ProjectTask.hpp"

#include <string>
#include <vector>

class wxCheckBox;
class wxChoice;
class wxStaticText;

namespace Slic3r {
class DynamicPrintConfig;

namespace GUI {

// GenOrca: the Snapmaker U1's print options, which mainline Orca does not offer.
//
// Before "Upload and Print" starts a print on a U1, Snapmaker's own slicer tells the printer which
// toolhead prints each filament and which pre-print steps to run, with three Klipper commands sent
// through Moonraker. The firmware refuses them once a print is running, so they cannot go in the
// G-code; they are sent here, just before Orca uploads and starts the file:
//   SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=<filament, from 0> MAP_EXTRUDER=<toolhead, from 0>
//   SET_PRINT_USED_EXTRUDERS EXTRUDERS=<toolheads, comma separated>
//   SET_PRINT_PREFERENCES BED_LEVEL=0|1 FLOW_CALIBRATE=0|1 [FLOW_CALIBRATE_EXTRUDERS=<toolheads>] TIME_LAPSE_CAMERA=0|1
// The loaded filament per toolhead comes from the printer's print_task_config object.
class U1PrintHostSendDialog : public PrintHostSendDialog
{
public:
    U1PrintHostSendDialog(const boost::filesystem::path& path,
                          PrintHostPostUploadActions     post_actions,
                          const wxArrayString&           groups,
                          const wxArrayString&           storage_paths,
                          const wxArrayString&           storage_names,
                          bool                           switch_to_device_tab,
                          std::string                    host,
                          std::vector<FilamentInfo>      filaments);

    void init() override;
    void EndModal(int ret) override;

    // True for a printer preset of the Snapmaker U1 that sends through Moonraker.
    static bool is_u1(const DynamicPrintConfig& printer_config);

private:
    struct Toolhead
    {
        bool        loaded{false};
        std::string type;
        std::string color; // #RRGGBB, empty when unknown
    };

    bool        read_printer();
    void        auto_map();
    std::string build_script() const;
    bool        send_script(const std::string& script, std::string& error) const;
    std::string url(const std::string& path) const;
    wxString    toolhead_label(int index) const;
    void        update_warning();

    std::string               m_host;
    std::vector<FilamentInfo> m_filaments;
    std::vector<Toolhead>     m_heads;
    std::vector<int>          m_map; // toolhead per filament row
    std::string               m_printer_state;
    bool                      m_printer_read{false};
    bool                      m_bed_level{true};
    bool                      m_flow_calibrate{false};
    bool                      m_time_lapse{false};

    std::vector<wxChoice*> m_choices;
    wxCheckBox*            m_cb_bed_level{nullptr};
    wxCheckBox*            m_cb_flow{nullptr};
    wxCheckBox*            m_cb_time_lapse{nullptr};
    wxStaticText*          m_warning{nullptr};
};

} // namespace GUI
} // namespace Slic3r
