#ifndef MW_MESH_GEN_GAMECONFIGURATION_H
#define MW_MESH_GEN_GAMECONFIGURATION_H

#include <filesystem>
#include <vector>
#include <string_view>

struct OpenMwConfig {
    std::vector<std::string> content;
    std::vector<std::string> groundCover;
    std::vector<std::filesystem::path> data;
    // The legacy flat reader cannot establish exclusive groundcover roles
    // when configuration composition, provider precedence or syntax is unknown.
    // Retain selected world inputs in that case; exact output/target identity
    // exclusion is independent of this flag.
    bool pluginRolesComplete = true;
};

std::filesystem::path getOpenMwCfgPath();

OpenMwConfig loadOpenMwCfg(const std::filesystem::path& cfg);

// OpenMW configuration paths and plugin resource names are UTF-8 even when
// Windows uses a different active ANSI code page.
std::filesystem::path openMwPathFromUtf8(std::string_view text);

std::vector<std::filesystem::path> resolveOpenMwPluginPaths(const OpenMwConfig& cfg);
std::vector<std::filesystem::path> filterSupportedPlugins(const std::vector<std::filesystem::path>& plugins);

std::vector<std::string> loadMwIni(const std::filesystem::path& ini);

#endif //MW_MESH_GEN_GAMECONFIGURATION_H
