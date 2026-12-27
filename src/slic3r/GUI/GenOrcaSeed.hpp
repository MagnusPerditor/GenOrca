#pragma once

namespace Slic3r::GUI::genorca {

// GenOrca: puts the content bundled in resources/genorca into the data folder.
// The bundled Maker Generators plugin is installed again whenever its version changes; the bundled
// printer, filament and process presets are copied into user/default once per profile set, and
// only where no preset of that name exists, so edits and deletions made in the app are kept.
// Call after the data folder is set and before presets and plugins are loaded.
void seed_bundled_content();

} // namespace Slic3r::GUI::genorca
