#include "GenOrcaColorByRegion.hpp"

#include "GenOrcaRegions.hpp"
#include "GUI_App.hpp"
#include "GUI_ObjectList.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "Plater.hpp"
#include "format.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/Utils/Http.hpp"

#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include <wx/base64.h>
#include <wx/busyinfo.h>
#include <wx/button.h>
#include <wx/choice.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dcbuffer.h>
#include <wx/dcmemory.h>
#include <wx/dialog.h>
#include <wx/image.h>
#include <wx/mstream.h>
#include <wx/panel.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/statbox.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/textdlg.h>

#include <algorithm>
#include <sstream>

namespace Slic3r::GUI::genorca {

namespace {

const char* CFG_SECTION = "genorca";
const char* CFG_API_KEY = "anthropic_api_key";
const char* CLAUDE_MODEL = "claude-sonnet-5-5";

struct Filament
{
    wxString name;
    wxColour color;
};

std::vector<Filament> project_filaments()
{
    std::vector<Filament> out;
    PresetBundle*         bundle = wxGetApp().preset_bundle;
    const auto*           colors = bundle->project_config.option<ConfigOptionStrings>("filament_colour");
    for (size_t i = 0; i < bundle->filament_presets.size(); ++i) {
        wxColour c(200, 200, 200);
        if (colors != nullptr && i < colors->values.size())
            c.Set(wxString::FromUTF8(colors->values[i]));
        out.push_back({wxString::FromUTF8(bundle->filament_presets[i]), c.IsOk() ? c : wxColour(200, 200, 200)});
    }
    return out;
}

// A pale colour per region number, for regions that have no filament yet.
wxColour region_tint(int id)
{
    static const unsigned char t[][3] = {{255, 214, 165}, {202, 255, 191}, {155, 246, 255}, {189, 178, 255}, {255, 198, 255},
                                         {253, 255, 182}, {160, 196, 255}, {255, 173, 173}, {212, 212, 170}, {170, 220, 210}};
    const auto& c = t[(id - 1) % 10];
    return wxColour(c[0], c[1], c[2]);
}

class ColorByRegionDialog;

class MapPanel : public wxPanel
{
public:
    MapPanel(wxWindow* parent, ColorByRegionDialog* dlg, const wxSize& size);

private:
    ColorByRegionDialog* m_dlg;
};

class ColorByRegionDialog : public wxDialog
{
public:
    ColorByRegionDialog(wxWindow* parent, int obj_idx, int vol_idx);

    // Draws the regions seen from above. With `numbered`, regions without a filament get a tint of their own.
    void draw_map(wxDC& dc, const wxSize& size, bool numbered) const;

private:
    void find();
    void build_rows();
    std::vector<RegionChoice> choices() const;
    void apply();
    void ask_claude();
    void copy_for_claude();
    void paste_answer();
    std::string build_prompt(const std::string& wish) const;
    void use_answer(const std::string& text, const wxString& who);
    void note(const wxString& text);
    std::string map_png_base64() const;
    bool ensure_api_key(std::string& key);

    int                   m_obj_idx;
    int                   m_vol_idx;
    indexed_triangle_set  m_mesh; // the part, placed in the world
    Transform3d           m_world;
    std::vector<Region>   m_regions;
    std::vector<Filament> m_filaments;

    wxScrolledWindow*      m_rows_panel{nullptr};
    std::vector<wxChoice*> m_filament_choice;
    std::vector<wxChoice*> m_depth_choice;
    MapPanel*              m_map{nullptr};
    wxSpinCtrlDouble*      m_depth{nullptr};
    wxTextCtrl*            m_bands{nullptr};
    wxTextCtrl*            m_prompt{nullptr};
    wxStaticText*          m_claude_note{nullptr};
};

MapPanel::MapPanel(wxWindow* parent, ColorByRegionDialog* dlg, const wxSize& size) : wxPanel(parent, wxID_ANY, wxDefaultPosition, size), m_dlg(dlg)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(this);
        m_dlg->draw_map(dc, GetClientSize(), false);
    });
}

ColorByRegionDialog::ColorByRegionDialog(wxWindow* parent, int obj_idx, int vol_idx)
    : wxDialog(parent, wxID_ANY, _L("Color by region"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    , m_obj_idx(obj_idx)
    , m_vol_idx(vol_idx)
    , m_filaments(project_filaments())
{
    const ModelObject* obj = wxGetApp().plater()->model().objects[obj_idx];
    const ModelVolume* vol = obj->volumes[vol_idx];
    m_world                = obj->instances.front()->get_matrix() * vol->get_matrix();
    TriangleMesh mesh      = vol->mesh();
    mesh.transform(m_world, true);
    m_mesh = mesh.its;

    const int em   = wxGetApp().em_unit();
    auto*     top  = new wxBoxSizer(wxVERTICAL);
    auto*     body = new wxBoxSizer(wxHORIZONTAL);

    auto* intro = new wxStaticText(this, wxID_ANY,
                                   _L("Pick a filament for each region. A region becomes its own part, coloured all the way "
                                      "down through the model, or only near its top if you choose Top only."));
    intro->Wrap(70 * em);
    top->Add(intro, 0, wxALL, em);

    m_map = new MapPanel(this, this, wxSize(32 * em, 32 * em));
    body->Add(m_map, 0, wxLEFT | wxRIGHT, em);

    auto* right = new wxBoxSizer(wxVERTICAL);
    m_rows_panel = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxSize(46 * em, 26 * em), wxVSCROLL);
    m_rows_panel->SetScrollRate(0, em);
    right->Add(m_rows_panel, 1, wxEXPAND);

    auto* opts = new wxFlexGridSizer(2, em / 2, em);
    opts->Add(new wxStaticText(this, wxID_ANY, _L("Top only depth (mm)")), 0, wxALIGN_CENTER_VERTICAL);
    m_depth = new wxSpinCtrlDouble(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(8 * em, -1), wxSP_ARROW_KEYS, 0.2, 50, 1.0, 0.2);
    opts->Add(m_depth);
    opts->Add(new wxStaticText(this, wxID_ANY, _L("Height bands at (mm)")), 0, wxALIGN_CENTER_VERTICAL);
    auto* band_row = new wxBoxSizer(wxHORIZONTAL);
    m_bands        = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(14 * em, -1));
    m_bands->SetHint(_L("e.g. 1.2, 2.4"));
    band_row->Add(m_bands);
    auto* refind = new wxButton(this, wxID_ANY, _L("Find regions again"));
    band_row->Add(refind, 0, wxLEFT, em / 2);
    opts->Add(band_row);
    right->Add(opts, 0, wxTOP, em);

    auto* claude_box = new wxStaticBoxSizer(wxVERTICAL, this, _L("Ask Claude (optional)"));
    m_prompt         = new wxTextCtrl(claude_box->GetStaticBox(), wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(-1, 4 * em), wxTE_MULTILINE);
    m_prompt->SetHint(_L("Describe the colours, e.g. \"bow in red, the rest in black\""));
    claude_box->Add(m_prompt, 0, wxEXPAND | wxALL, em / 3);
    auto* claude_row = new wxBoxSizer(wxHORIZONTAL);
    auto* ask        = new wxButton(claude_box->GetStaticBox(), wxID_ANY, _L("Ask Claude"));
    auto* key        = new wxButton(claude_box->GetStaticBox(), wxID_ANY, _L("API key..."));
    claude_row->Add(ask);
    claude_row->Add(key, 0, wxLEFT, em / 2);
    claude_box->Add(claude_row, 0, wxALL, em / 3);
    // Without an API key: copy the question into a Claude chat, then paste Claude's answer back.
    auto* chat_hint = new wxStaticText(claude_box->GetStaticBox(), wxID_ANY,
                                       _L("No API key? Copy for Claude, paste it into a Claude chat (add the picture too), then copy Claude's reply and press Paste answer."));
    chat_hint->Wrap(40 * em);
    claude_box->Add(chat_hint, 0, wxALL, em / 3);
    auto* chat_row   = new wxBoxSizer(wxHORIZONTAL);
    auto* copy_text  = new wxButton(claude_box->GetStaticBox(), wxID_ANY, _L("Copy for Claude"));
    auto* copy_pic   = new wxButton(claude_box->GetStaticBox(), wxID_ANY, _L("Copy picture"));
    auto* paste      = new wxButton(claude_box->GetStaticBox(), wxID_ANY, _L("Paste answer"));
    chat_row->Add(copy_text);
    chat_row->Add(copy_pic, 0, wxLEFT, em / 2);
    chat_row->Add(paste, 0, wxLEFT, em / 2);
    claude_box->Add(chat_row, 0, wxALL, em / 3);
    copy_text->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { copy_for_claude(); });
    copy_pic->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        wxBitmap bmp(768, 768, 24);
        {
            wxMemoryDC dc(bmp);
            draw_map(dc, wxSize(768, 768), true);
            dc.SelectObject(wxNullBitmap);
        }
        if (wxTheClipboard->Open()) {
            wxTheClipboard->SetData(new wxBitmapDataObject(bmp));
            wxTheClipboard->Close();
            note(_L("Picture copied. Paste it into the Claude chat too."));
        }
    });
    paste->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { paste_answer(); });
    m_claude_note = new wxStaticText(claude_box->GetStaticBox(), wxID_ANY, wxEmptyString);
    claude_box->Add(m_claude_note, 0, wxEXPAND | wxALL, em / 3);
    right->Add(claude_box, 0, wxEXPAND | wxTOP, em);

    body->Add(right, 1, wxEXPAND | wxRIGHT, em);
    top->Add(body, 1, wxEXPAND);

    auto* buttons = new wxStdDialogButtonSizer();
    auto* ok      = new wxButton(this, wxID_OK, _L("Make parts"));
    buttons->AddButton(ok);
    buttons->AddButton(new wxButton(this, wxID_CANCEL, _L("Cancel")));
    buttons->Realize();
    top->Add(buttons, 0, wxEXPAND | wxALL, em);

    refind->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { find(); });
    ask->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ask_claude(); });
    key->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        wxPasswordEntryDialog dlg(this, _L("Your Anthropic API key (from console.anthropic.com). It is kept in GenOrca's settings on this computer."),
                                  _L("Claude API key"), wxString::FromUTF8(wxGetApp().app_config->get(CFG_SECTION, CFG_API_KEY)));
        if (dlg.ShowModal() == wxID_OK)
            wxGetApp().app_config->set(CFG_SECTION, CFG_API_KEY, dlg.GetValue().ToUTF8().data());
    });
    ok->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { apply(); });

    SetSizerAndFit(top);
    find();
    wxGetApp().UpdateDlgDarkUI(this);
    CenterOnParent();
}

void ColorByRegionDialog::find()
{
    RegionOptions options;
    std::stringstream ss(m_bands->GetValue().ToUTF8().data());
    std::string       item;
    while (std::getline(ss, item, ',')) {
        try {
            if (item.find_first_not_of(" \t") != std::string::npos)
                options.band_cuts.push_back(std::stod(item));
        } catch (...) {
        }
    }
    {
        wxBusyCursor wait;
        m_regions = find_regions(m_mesh, options);
    }
    build_rows();
    m_map->Refresh();
}

void ColorByRegionDialog::build_rows()
{
    m_rows_panel->DestroyChildren();
    m_filament_choice.clear();
    m_depth_choice.clear();
    const int em   = wxGetApp().em_unit();
    auto*     grid = new wxFlexGridSizer(4, em / 3, em / 2);
    grid->AddGrowableCol(1);

    wxArrayString fil;
    fil.Add(_L("Base (keep)"));
    for (size_t i = 0; i < m_filaments.size(); ++i)
        fil.Add(wxString::Format("%d: %s", int(i + 1), m_filaments[i].name));
    wxArrayString depth;
    depth.Add(_L("All the way down"));
    depth.Add(_L("Top only"));

    if (m_regions.empty())
        grid->Add(new wxStaticText(m_rows_panel, wxID_ANY, _L("No regions found.")));
    for (const Region& r : m_regions) {
        grid->Add(new wxStaticText(m_rows_panel, wxID_ANY, wxString::Format("%d", r.id)), 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(new wxStaticText(m_rows_panel, wxID_ANY, wxString::FromUTF8(r.label)), 0, wxALIGN_CENTER_VERTICAL);
        auto* f = new wxChoice(m_rows_panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, fil);
        f->SetSelection(0);
        f->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { m_map->Refresh(); });
        grid->Add(f);
        auto* d = new wxChoice(m_rows_panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, depth);
        d->SetSelection(0);
        // Bodies and bands are whole by nature.
        d->Enable(r.kind == Region::Kind::Top || r.kind == Region::Kind::Slope);
        grid->Add(d);
        m_filament_choice.push_back(f);
        m_depth_choice.push_back(d);
    }
    m_rows_panel->SetSizer(grid);
    m_rows_panel->FitInside();
    m_rows_panel->Layout();
    wxGetApp().UpdateDlgDarkUI(this);
}

std::vector<RegionChoice> ColorByRegionDialog::choices() const
{
    std::vector<RegionChoice> out;
    for (size_t i = 0; i < m_regions.size() && i < m_filament_choice.size(); ++i) {
        RegionChoice c;
        c.region   = m_regions[i].id;
        c.filament = std::max(0, m_filament_choice[i]->GetSelection());
        c.depth    = m_depth_choice[i]->IsEnabled() && m_depth_choice[i]->GetSelection() == 1 ? m_depth->GetValue() : 0.;
        out.push_back(c);
    }
    return out;
}

void ColorByRegionDialog::draw_map(wxDC& dc, const wxSize& size, bool numbered) const
{
    dc.SetBackground(wxBrush(wxColour(250, 250, 250)));
    dc.Clear();
    BoundingBox bb;
    for (const Region& r : m_regions)
        if (r.kind != Region::Kind::Band)
            for (const ExPolygon& ex : r.footprint)
                bb.merge(ex.contour.points);
    if (!bb.defined)
        for (const Region& r : m_regions)
            for (const ExPolygon& ex : r.footprint)
                bb.merge(ex.contour.points);
    if (!bb.defined)
        return;
    const double margin = 10;
    const double w = std::max<double>(1., double(bb.size().x())), h = std::max<double>(1., double(bb.size().y()));
    const double s = std::min((size.x - 2 * margin) / w, (size.y - 2 * margin) / h);
    auto to_px = [&](const Point& p) {
        return wxPoint(int(margin + (p.x() - bb.min.x()) * s), int(size.y - margin - (p.y() - bb.min.y()) * s));
    };
    auto pts = [&](const Polygon& poly) {
        std::vector<wxPoint> v;
        v.reserve(poly.points.size());
        for (const Point& p : poly.points)
            v.push_back(to_px(p));
        return v;
    };
    const std::vector<RegionChoice> chosen = m_filament_choice.empty() ? std::vector<RegionChoice>() : choices();
    auto fill_of = [&](const Region& r) {
        for (const RegionChoice& c : chosen)
            if (c.region == r.id && c.filament > 0 && c.filament <= int(m_filaments.size()))
                return m_filaments[c.filament - 1].color;
        return numbered ? region_tint(r.id) : wxColour(215, 215, 215);
    };

    // Lower first, so higher regions are drawn over them; bands are not drawn.
    std::vector<const Region*> order;
    for (const Region& r : m_regions)
        if (r.kind != Region::Kind::Band)
            order.push_back(&r);
    std::stable_sort(order.begin(), order.end(), [](const Region* a, const Region* b) { return a->z_top < b->z_top; });
    dc.SetPen(wxPen(wxColour(60, 60, 60), 1));
    for (const Region* r : order)
        for (const ExPolygon& ex : r->footprint) {
            std::vector<wxPoint> c = pts(ex.contour);
            dc.SetBrush(wxBrush(fill_of(*r)));
            dc.DrawPolygon(int(c.size()), c.data());
            dc.SetBrush(wxBrush(wxColour(250, 250, 250)));
            for (const Polygon& hole : ex.holes) {
                std::vector<wxPoint> hp = pts(hole);
                dc.DrawPolygon(int(hp.size()), hp.data());
            }
        }
    // Region numbers at their centres.
    dc.SetFont(wxFont(wxFontInfo(numbered ? 14 : 9).Bold()));
    for (const Region* r : order) {
        const wxPoint  p = to_px(Point(coord_t(r->centroid.x() / SCALING_FACTOR), coord_t(r->centroid.y() / SCALING_FACTOR)));
        const wxString t = wxString::Format("%d", r->id);
        const wxSize   e = dc.GetTextExtent(t);
        dc.SetBrush(wxBrush(*wxWHITE));
        dc.SetPen(wxPen(wxColour(60, 60, 60), 1));
        dc.DrawRectangle(p.x - e.x / 2 - 2, p.y - e.y / 2 - 1, e.x + 4, e.y + 2);
        dc.SetTextForeground(*wxBLACK);
        dc.DrawText(t, p.x - e.x / 2, p.y - e.y / 2);
    }
}

std::string ColorByRegionDialog::map_png_base64() const
{
    const wxSize size(768, 768);
    wxBitmap     bmp(size.x, size.y, 24);
    {
        wxMemoryDC dc(bmp);
        draw_map(dc, size, true);
        dc.SelectObject(wxNullBitmap);
    }
    if (wxImage::FindHandler(wxBITMAP_TYPE_PNG) == nullptr)
        wxImage::AddHandler(new wxPNGHandler);
    wxMemoryOutputStream out;
    if (!bmp.ConvertToImage().SaveFile(out, wxBITMAP_TYPE_PNG))
        return {};
    std::vector<char> data(out.GetLength());
    out.CopyTo(data.data(), data.size());
    return wxBase64Encode(data.data(), data.size()).ToStdString();
}

bool ColorByRegionDialog::ensure_api_key(std::string& key)
{
    key = wxGetApp().app_config->get(CFG_SECTION, CFG_API_KEY);
    if (!key.empty())
        return true;
    wxPasswordEntryDialog dlg(this, _L("To ask Claude, enter your Anthropic API key (from console.anthropic.com). It is kept in GenOrca's settings on this computer."),
                              _L("Claude API key"));
    if (dlg.ShowModal() != wxID_OK || dlg.GetValue().IsEmpty())
        return false;
    key = dlg.GetValue().ToUTF8().data();
    wxGetApp().app_config->set(CFG_SECTION, CFG_API_KEY, key);
    return true;
}

std::string ColorByRegionDialog::build_prompt(const std::string& wish) const
{
    nlohmann::json regions = nlohmann::json::array();
    for (const Region& r : m_regions) {
        const char* kind = r.kind == Region::Kind::Top ? "flat top" : r.kind == Region::Kind::Slope ? "sloped top" :
                           r.kind == Region::Kind::Body ? "separate body" : "height band";
        regions.push_back({{"id", r.id}, {"kind", kind}, {"label", r.label}, {"area_mm2", std::round(r.area)},
                           {"top_mm", r.z_top}, {"bottom_mm", r.z_bottom}, {"centre_mm", {std::round(r.centroid.x()), std::round(r.centroid.y())}}});
    }
    nlohmann::json filaments = nlohmann::json::array();
    for (size_t i = 0; i < m_filaments.size(); ++i)
        filaments.push_back({{"number", i + 1}, {"name", m_filaments[i].name.ToUTF8().data()},
                             {"colour", m_filaments[i].color.GetAsString(wxC2S_HTML_SYNTAX).ToUTF8().data()}});
    const std::string object_name = wxGetApp().plater()->model().objects[m_obj_idx]->name;

    std::ostringstream prompt;
    prompt << "You are helping colour a 3D print in a slicer. The model \"" << object_name
           << "\" has been split into regions by its shape. The picture (if attached) shows them seen from above, each with "
              "its number (regions that are higher are drawn over lower ones). Heights are in mm above the print bed; "
              "centre_mm is where the region sits, seen from above (x to the right, y to the back).\n\n"
           << "Regions:\n" << regions.dump(1) << "\n\nFilaments loaded:\n" << filaments.dump(1)
           << "\n\nWhat the user wants: " << (wish.empty() ? std::string("(see the user's message)") : wish)
           << "\n\nChoose a filament number for each region that should get one (0 leaves it in the base filament), and whether "
              "the colour should go all the way down through the model (\"full\") or only near its top (\"top\"). "
              "Reply with JSON only, no other text: "
              "{\"assignments\":[{\"region\":1,\"filament\":2,\"depth\":\"full\"}],\"note\":\"one short sentence for the user\"}";
    return prompt.str();
}

void ColorByRegionDialog::note(const wxString& text)
{
    m_claude_note->SetLabel(text);
    m_claude_note->Wrap(40 * wxGetApp().em_unit());
    Layout();
}

// Reads Claude's JSON answer (from the API or pasted from a chat) into the region choices.
void ColorByRegionDialog::use_answer(const std::string& text, const wxString& who)
{
    try {
        const size_t a = text.find('{'), b = text.rfind('}');
        if (a == std::string::npos || b == std::string::npos || b < a)
            throw std::runtime_error("no JSON in the reply");
        const nlohmann::json answer = nlohmann::json::parse(text.substr(a, b - a + 1));
        int set = 0;
        for (const auto& item : answer.at("assignments")) {
            const int id = item.value("region", 0), fil = item.value("filament", 0);
            for (size_t i = 0; i < m_regions.size(); ++i)
                if (m_regions[i].id == id && fil >= 0 && fil <= int(m_filaments.size())) {
                    m_filament_choice[i]->SetSelection(fil);
                    if (m_depth_choice[i]->IsEnabled())
                        m_depth_choice[i]->SetSelection(item.value("depth", std::string("full")) == "top" ? 1 : 0);
                    ++set;
                }
        }
        note(format_wxstr(_L("%1% set %2% regions. %3% Check them, then press Make parts."), who, set,
                          wxString::FromUTF8(answer.value("note", std::string()))));
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "GenOrca: unexpected answer from Claude: " << ex.what();
        note(_L("Claude's answer could not be read. Copy Claude's whole reply (it should contain the JSON) and try again, or set the regions yourself."));
    }
    m_map->Refresh();
}

void ColorByRegionDialog::copy_for_claude()
{
    const std::string text = build_prompt(m_prompt->GetValue().ToUTF8().data());
    if (wxTheClipboard->Open()) {
        wxTheClipboard->SetData(new wxTextDataObject(wxString::FromUTF8(text)));
        wxTheClipboard->Close();
        note(_L("Copied. Paste it into a Claude chat; for a better answer also press Copy picture and paste that too."));
    }
}

void ColorByRegionDialog::paste_answer()
{
    std::string text;
    if (wxTheClipboard->Open()) {
        if (wxTheClipboard->IsSupported(wxDF_UNICODETEXT) || wxTheClipboard->IsSupported(wxDF_TEXT)) {
            wxTextDataObject data;
            wxTheClipboard->GetData(data);
            text = data.GetText().ToUTF8().data();
        }
        wxTheClipboard->Close();
    }
    if (text.empty()) {
        note(_L("Nothing to paste. Copy Claude's reply first."));
        return;
    }
    use_answer(text, _L("Claude"));
}

void ColorByRegionDialog::ask_claude()
{
    const std::string wish = m_prompt->GetValue().ToUTF8().data();
    if (wish.empty()) {
        note(_L("Describe the colours you want first."));
        return;
    }
    std::string key;
    if (!ensure_api_key(key))
        return;

    const std::string png = map_png_base64();
    nlohmann::json    content = nlohmann::json::array();
    if (!png.empty())
        content.push_back({{"type", "image"}, {"source", {{"type", "base64"}, {"media_type", "image/png"}, {"data", png}}}});
    content.push_back({{"type", "text"}, {"text", build_prompt(wish)}});
    const nlohmann::json request = {{"model", CLAUDE_MODEL}, {"max_tokens", 1500}, {"messages", {{{"role", "user"}, {"content", content}}}}};

    std::string reply, error;
    {
        wxBusyInfo info(_L("Asking Claude..."), this);
        Http::post("https://api.anthropic.com/v1/messages")
            .header("x-api-key", key)
            .header("anthropic-version", "2023-06-01")
            .header("content-type", "application/json")
            .set_post_body(request.dump())
            .timeout_connect(10)
            .timeout_max(180)
            .on_complete([&](std::string body, unsigned) { reply = std::move(body); })
            .on_error([&](std::string body, std::string err, unsigned status) {
                error = err;
                try {
                    error = nlohmann::json::parse(body).at("error").at("message").get<std::string>();
                } catch (...) {
                }
                if (status == 401)
                    error += " (check the API key)";
            })
            .perform_sync();
    }
    if (reply.empty()) {
        note(format_wxstr(_L("Claude could not be reached: %1%\nYou can use Copy for Claude with a Claude chat instead."), error));
        return;
    }
    std::string text;
    try {
        for (const auto& block : nlohmann::json::parse(reply).at("content"))
            if (block.value("type", "") == "text")
                text += block.value("text", "");
    } catch (...) {
    }
    use_answer(text, _L("Claude"));
}

void ColorByRegionDialog::apply()
{
    const std::vector<RegionChoice> chosen = choices();
    if (std::none_of(chosen.begin(), chosen.end(), [](const RegionChoice& c) { return c.filament > 0; })) {
        MessageDialog(this, _L("Pick a filament for at least one region."), _L("Color by region"), wxOK | wxICON_INFORMATION).ShowModal();
        return;
    }
    TriangleMesh             rest;
    std::vector<ColoredPart> parts;
    try {
        wxBusyCursor wait;
        parts = make_parts(m_mesh, m_regions, chosen, rest);
    } catch (const std::exception& ex) {
        MessageDialog(this, wxString::FromUTF8(ex.what()), _L("Color by region"), wxOK | wxICON_WARNING).ShowModal();
        return;
    }
    if (parts.empty()) {
        MessageDialog(this, _L("None of the chosen regions could be cut out of the model."), _L("Color by region"), wxOK | wxICON_WARNING).ShowModal();
        return;
    }

    Plater* plater = wxGetApp().plater();
    plater->take_snapshot("Color by region");
    ModelObject*      obj = plater->model().objects[m_obj_idx];
    ModelVolume*      vol = obj->volumes[m_vol_idx];
    const Transform3d inv = m_world.inverse();
    const std::string base_name = vol->name;
    for (ColoredPart& p : parts) {
        p.mesh.transform(inv, true);
        ModelVolume* nv = obj->add_volume(*vol, std::move(p.mesh));
        nv->name        = base_name + " - " + p.name;
        nv->config.set("extruder", p.filament);
        nv->source = ModelVolume::Source();
    }
    if (rest.empty() || rest.its.indices.size() < 4) {
        obj->delete_volume(size_t(m_vol_idx));
    } else {
        rest.transform(inv, true);
        vol->set_mesh(std::move(rest));
        vol->reset_extra_facets(); // the old painting does not fit the cut mesh
        vol->calculate_convex_hull();
        vol->invalidate_convex_hull_2d();
        vol->set_new_unique_id();
        vol->source = ModelVolume::Source();
    }
    obj->invalidate_bounding_box();
    ObjectList* list = wxGetApp().obj_list();
    list->add_volumes_to_object_in_list(size_t(m_obj_idx));
    list->changed_object(m_obj_idx);
    EndModal(wxID_OK);
}

} // namespace

void open_color_by_region()
{
    ObjectList*      list = wxGetApp().obj_list();
    std::vector<int> obj_idxs, vol_idxs;
    list->get_selection_indexes(obj_idxs, vol_idxs);
    if (obj_idxs.empty())
        return;
    const int    obj_idx = obj_idxs.front();
    ModelObject* obj     = wxGetApp().plater()->model().objects[obj_idx];
    int          vol_idx = vol_idxs.empty() ? -1 : vol_idxs.front();
    if (vol_idx < 0) {
        // A whole object: its one model part. With several parts, pick the part in the list first.
        for (size_t i = 0; i < obj->volumes.size(); ++i)
            if (obj->volumes[i]->is_model_part()) {
                if (vol_idx >= 0) {
                    MessageDialog(wxGetApp().mainframe, _L("This object has several parts. Select the part to colour in the object list."),
                                  _L("Color by region"), wxOK | wxICON_INFORMATION).ShowModal();
                    return;
                }
                vol_idx = int(i);
            }
    }
    if (vol_idx < 0 || vol_idx >= int(obj->volumes.size()) || !obj->volumes[vol_idx]->is_model_part())
        return;
    ColorByRegionDialog dlg(wxGetApp().mainframe, obj_idx, vol_idx);
    dlg.ShowModal();
}

} // namespace Slic3r::GUI::genorca
