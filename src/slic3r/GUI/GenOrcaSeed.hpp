#pragma once

namespace Slic3r {
class AppConfig;
}

namespace Slic3r::GUI::genorca {

// GenOrca: puts the content bundled in resources/genorca into the data folder.
// The bundled Maker Generators plugin is installed again whenever its version changes; the bundled
// printer, filament and process presets are copied into user/default once per profile set, and
// only where no preset of that name exists, so edits and deletions made in the app are kept.
// Call after the data folder is set and before presets and plugins are loaded.
void seed_bundled_content();

// GenOrca: the printers a regular OrcaSlicer install is connected to (its "local machines": address,
// name, printer agent and access code, plus the last selected printer per agent) are copied from its
// OrcaSlicer.conf once, so GenOrca's Device tab and sending work without connecting each printer again.
// Printers GenOrca already knows are left as they are. Call once the app config is loaded.
void import_orca_connections(AppConfig& app_config);

} // namespace Slic3r::GUI::genorca
