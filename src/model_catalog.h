// model_catalog.h - which models are actually on disk, and their descriptions.
//
// The in-app model picker needs to offer only models that are downloaded, or
// it would let the user choose something that cannot load and then fail on
// restart. This scans models\ beside the executable and matches what it finds
// against tools\languages.tsv, the same catalog the chooser and the fetcher
// use, so all three agree about what exists and how it is named.
//
// The .tsv is parsed rather than the filenames alone, because the folder name
// carries the language and size but not the architecture number the engine
// needs ("english-stream-medium" -> arch 5). Re-deriving that from the name
// would be a second copy of the same mapping.

#ifndef OLAS_MODEL_CATALOG_H
#define OLAS_MODEL_CATALOG_H

#include <string>
#include <vector>

namespace olas {

// One model that is present on disk and understood.
struct InstalledModel {
    std::string folder;       // "english-stream-medium"
    std::string language;     // "en"
    int         arch = 0;     // ARCH_* value the engine wants
    std::string label;        // "English (Medium)" - for the menu
    std::string tag;          // "en-med" - for the pane header
};

// Scans `models_dir` (absolute) against `catalog_path` (tools\languages.tsv)
// and returns the models that are both listed and present.
//
// Present means the folder exists and the file the layout's sentinel names is
// there: streaming_config.json for a streaming model, the merged decoder for a
// community one. A half-downloaded folder is therefore not offered.
//
// Returns an empty vector if either path is missing - the caller decides
// whether that is an error.
std::vector<InstalledModel> scan_installed_models(const std::string &models_dir,
                                                  const std::string &catalog_path);

// Where the catalog is expected, based on the executable's directory:
//   <exe>\tools\languages.tsv   (a release, or a cmake build tree with the
//                                tools folder copied in)
//   <exe>\..\tools\languages.tsv (a cmake build tree, tools still in the repo)
// Returns the first that exists, or an empty string.
std::string find_catalog_path();

// Path to models\ beside the executable.
std::string models_dir_beside_exe();

} // namespace olas

#endif  // OLAS_MODEL_CATALOG_H
