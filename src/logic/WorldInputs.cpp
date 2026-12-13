#include "WorldInputs.h"

#include <algorithm>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "WriteControl.h"

namespace fs = std::filesystem;
namespace {
std::string utf8(const fs::path& path) {
    const auto text=path.generic_u8string();
    return {reinterpret_cast<const char*>(text.data()),text.size()};
}
std::string resourceKey(std::string name) {
    std::replace(name.begin(),name.end(),'\\','/');
    for(auto& c:name)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
    return name;
}

class PathKeys {
    std::unordered_map<fs::path,std::string> keys;
public:
    const std::string& get(const fs::path& input) {
        const auto found=keys.find(input);
        if(found!=keys.end())return found->second;
        std::error_code ec;
        auto path=fs::weakly_canonical(input,ec);
        if(ec) {
            ec.clear();path=fs::absolute(input,ec);
            if(ec)path=input;
            path=path.lexically_normal();
        }
        auto key=utf8(path);
#ifdef _WIN32
        // Windows paths use case-insensitive resource names. Non-ASCII bytes
        // remain intact; equivalent() below covers exact output/target aliases.
        for(auto& c:key)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
#endif
        return keys.emplace(input,std::move(key)).first->second;
    }
};
}

OpenMwPluginInputs resolveOpenMwPluginInputs(const OpenMwConfig& config,
    const PluginResolutionProgress& progress,const std::function<void()>& checkpoint) {
    OpenMwPluginInputs result;
    PathKeys identities;
    std::unordered_map<std::string,std::optional<fs::path>> resolved;
    std::unordered_set<std::string> contentNames,contentPaths;
    std::vector<std::pair<std::string,fs::path>> groundcover;
    for(const auto& name:config.content)contentNames.insert(resourceKey(name));
    const auto total=config.content.size()+config.groundCover.size();
    std::size_t completed=0;
    const auto check=[&] {writeCheckpoint();if(checkpoint)checkpoint();};
    const auto add=[&](const std::string& name,bool isGroundcover) {
        check();
        if(progress)progress(completed,total,"Resolving plugin paths: "+name);
        auto [cached,inserted]=resolved.try_emplace(name);
        if(inserted) {
            for(auto data=config.data.rbegin();data!=config.data.rend();++data) {
                check();
                const auto candidate=*data/openMwPathFromUtf8(name);
                if(fs::exists(candidate)) {cached->second=candidate;break;}
            }
        }
        if(cached->second) {
            result.allFiles.push_back(*cached->second);
            if(isGroundcover)groundcover.emplace_back(name,*cached->second);
            else contentPaths.insert(identities.get(*cached->second));
        }
        ++completed;
        if(progress)progress(completed,total,"Resolved plugin paths: "+name);
    };
    for(const auto& name:config.content)add(name,false);
    for(const auto& name:config.groundCover)add(name,true);
    if(!config.pluginRolesComplete)return result;
    std::unordered_set<std::string> added;
    for(const auto& [name,path]:groundcover) {
        check();const auto& identity=identities.get(path);
        if(!contentNames.contains(resourceKey(name))&&!contentPaths.contains(identity)&&added.insert(identity).second)
            result.groundcoverOnlyFiles.push_back(path);
    }
    return result;
}

WorldInputSelection selectWorldInputFiles(const std::vector<fs::path>& inputs,
    const OpenMwConfig* config,const std::vector<fs::path>& excludedWorldFiles) {
    if(!config)return selectWorldInputFiles(inputs,std::vector<fs::path>{},excludedWorldFiles);
    return selectWorldInputFiles(inputs,resolveOpenMwPluginInputs(*config).groundcoverOnlyFiles,excludedWorldFiles);
}

WorldInputSelection selectWorldInputFiles(const std::vector<fs::path>& inputs,
    const std::vector<fs::path>& groundcoverOnlyProviders,const std::vector<fs::path>& excludedWorldFiles) {
    WorldInputSelection result;
    PathKeys identities;
    std::unordered_set<std::string> groundcover,excluded;
    for(const auto& path:groundcoverOnlyProviders)if(!path.empty())groundcover.insert(identities.get(path));
    for(const auto& path:excludedWorldFiles)if(!path.empty())excluded.insert(identities.get(path));
    for(const auto& path:inputs) {
        writeCheckpoint();
        const auto& identity=identities.get(path);
        bool self=excluded.contains(identity);
        // Only the small output/repair-target list needs physical-file checks
        // for hard-link aliases. Configured provider membership is set-based.
        if(!self)for(const auto& target:excludedWorldFiles) {
            if(target.empty())continue;
            std::error_code ec;
            if(fs::equivalent(path,target,ec)&&!ec) {self=true;break;}
        }
        if(self) {
            result.excludedOutputOrTarget.push_back(path);
            result.placementMetadataFiles.push_back(path);
        } else if(groundcover.contains(identity)) {
            result.excludedGroundcover.push_back(path);
            result.placementMetadataFiles.push_back(path);
        } else result.worldFiles.push_back(path);
    }
    return result;
}
