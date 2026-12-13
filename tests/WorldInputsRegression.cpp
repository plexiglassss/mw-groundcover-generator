// SPDX-License-Identifier: MIT
#include "logic/WorldInputs.h"
#include "logic/PluginImport.h"
#include "logic/WriteControl.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs=std::filesystem;
namespace {
int checks=0;
void require(bool value,const char* why) {++checks;if(!value)throw std::runtime_error(why);}
std::string utf8(const fs::path& path) {
    const auto text=path.u8string();return {reinterpret_cast<const char*>(text.data()),text.size()};
}
void touch(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path,std::ios::binary);output<<"not an ESP: role selection must not parse records";
    output.close();if(!output)throw std::runtime_error("Cannot create role fixture");
}
struct Cleanup {fs::path path;~Cleanup(){std::error_code ec;fs::remove_all(path,ec);}};
}

int main() {
    try {
        const auto root=fs::temp_directory_path()/("mwgc-world-inputs-"+
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Cleanup cleanup{root};fs::create_directories(root);
        const auto low=root/"low",high=root/"high",build=root/"build";
        const auto world=low/"world.esm",tree=low/"trees_and_rocks.esp",overlap=high/"overlap.esp";
        const auto lowerGround=low/"decorations.esp",ground=high/"decorations.esp",output=build/"decorations.esp";
        for(const auto& path:{world,tree,overlap,lowerGround,ground,output})touch(path);
        OpenMwConfig config{{"world.esm","trees_and_rocks.esp","overlap.esp","unresolved.esp"},
            {"decorations.esp","overlap.esp"},{low,high}};
        std::size_t completed=0,total=0,callbacks=0;
        const auto resolved=resolveOpenMwPluginInputs(config,[&](std::size_t done,std::size_t count,const std::string&) {
            require(done>=completed&&done<=count,"resolution progress remains monotonic and bounded");
            completed=done;total=count;++callbacks;
        });
        require(callbacks>0&&completed==total&&total==6,"resolution reports all configured names including unresolved ones");
        require(resolved.allFiles==resolveOpenMwPluginPaths(config),"complete imported list preserves existing resolution and order");
        require(resolved.groundcoverOnlyFiles==std::vector<fs::path>{ground},"only actual winning groundcover-only provider receives excluded role");
        const auto selected=selectWorldInputFiles(resolved.allFiles,&config,{output});
        require(selected.worldFiles==std::vector<fs::path>{world,tree,overlap,overlap},"world content and content-groundcover overlap remain in caller order");
        require(selected.excludedGroundcover==std::vector<fs::path>{ground},"installed groundcover excluded even when output is a different file with same basename");
        require(selected.excludedOutputOrTarget.empty(),"same basename in another directory is not mistaken for output identity");
        require(selected.placementMetadataFiles==std::vector<fs::path>{ground},"excluded groundcover remains available for separate placement-only metadata");
        const auto explicitLower=selectWorldInputFiles({lowerGround,world,ground},&config);
        require(explicitLower.worldFiles==std::vector<fs::path>{lowerGround,world},"non-winning explicit file with same groundcover basename remains a world input");
        require(explicitLower.excludedGroundcover==std::vector<fs::path>{ground},"classification follows winning provider identity");
        const auto manual=selectWorldInputFiles({ground,tree});
        require(manual.worldFiles==std::vector<fs::path>{ground,tree}&&manual.placementMetadataFiles.empty(),"manual inputs without selected OpenMW config keep their explicit semantics");

        auto reordered=config;reordered.data={high,low};
        const auto otherWinner=selectWorldInputFiles({lowerGround,ground,tree},&reordered);
        require(otherWinner.excludedGroundcover==std::vector<fs::path>{lowerGround}
            &&otherWinner.worldFiles==std::vector<fs::path>{ground,tree},"reordering data roots changes classification to the actual new winner");
        auto overlapping=config;overlapping.content.push_back("decorations.esp");
        require(selectWorldInputFiles({ground},&overlapping).worldFiles==std::vector<fs::path>{ground},"explicit content membership takes precedence over groundcover membership");
        OpenMwConfig caseOverlap{{"OVERLAP.ESP"},{"overlap.esp"},{high}};
        require(selectWorldInputFiles({overlap},&caseOverlap).worldFiles==std::vector<fs::path>{overlap},"case-only content declaration preserves its groundcover overlap");

        const auto exact=selectWorldInputFiles({world,output,tree,ground},&config,{output});
        require(exact.worldFiles==std::vector<fs::path>{world,tree},"selected output is excluded from world sources");
        require(exact.excludedOutputOrTarget==std::vector<fs::path>{output},"selected output has separate exclusion reason");
        require(exact.placementMetadataFiles==std::vector<fs::path>{output,ground},"metadata sources preserve original input precedence across exclusion reasons");
        const auto alias=build/"."/"unused"/".."/"decorations.esp";
        fs::create_directories(build/"unused");
        require(selectWorldInputFiles({output},nullptr,{alias}).worldFiles.empty(),"normalized output path alias cannot become self input");
        const auto hardlink=build/"linked-output.esp";fs::create_hard_link(output,hardlink);
        require(selectWorldInputFiles({hardlink},nullptr,{output}).worldFiles.empty(),"hard-linked output alias is excluded by physical file identity");
        const auto unicode=build/fs::path(u8"target-\u00e9.esp");touch(unicode);
        require(selectWorldInputFiles({unicode},nullptr,{unicode}).worldFiles.empty(),"native Unicode output path retains exact identity");
        const auto repair=selectWorldInputFiles({world,ground,output,overlap},&config,{ground,output});
        require(repair.worldFiles==std::vector<fs::path>{world,overlap},"Regenerate/Fix source and output remain separate from world inputs");
        require(repair.excludedOutputOrTarget==std::vector<fs::path>{ground,output}
            &&repair.excludedGroundcover.empty(),"repair target reason wins without duplicating metadata entries");

        const auto cfg=root/"openmw.cfg";
        {
            std::ofstream text(cfg);
            for(const auto& path:config.data)text<<"data=\""<<utf8(path)<<"\"\n";
            for(const auto& name:config.content)text<<"content="<<name<<'\n';
            for(const auto& name:config.groundCover)text<<"groundcover="<<name<<'\n';
        }
        const auto imported=prepareOpenMwImport(cfg,{});
        require(loadOpenMwCfg(cfg).pluginRolesComplete,"ordinary absolute flat configuration retains safe role filtering");
        require(imported.loadOrder&&imported.loadOrder->get().size()==5&&!imported.allowManualAdd,"OpenMW import retains all rows for selecting targets");
        require(imported.loadOrder->getGroundcoverOnlyFiles()==std::vector<fs::path>{ground},"import retains groundcover provider roles independently of visible rows");
        require(imported.loadOrder->selectWorldInputs({output}).worldFiles==selected.worldFiles,"imported world selection matches direct config selection");
        auto clone=imported.loadOrder->clone();
        require(clone->getSourceConfig()==fs::absolute(cfg)&&clone->getGroundcoverOnlyFiles()==std::vector<fs::path>{ground},"worker load-order clone preserves config and input roles");
        clone->remove("overlap.esp");
        require(clone->selectWorldInputs().worldFiles==std::vector<fs::path>{world,tree},"removing selected world rows remains honored after role classification");
        require(imported.loadOrder->get().size()==5,"private clone edits do not change visible imported list");
        LastModifiedLoadOrder modified;
        modified.insert({tree,ground});modified.setGroundcoverOnlyFiles({ground});modified.setSourceConfig(cfg);
        auto modifiedClone=modified.clone();
        require(modifiedClone->getGroundcoverOnlyFiles()==std::vector<fs::path>{ground}
            &&modifiedClone->selectWorldInputs().worldFiles==std::vector<fs::path>{tree},"last-modified clone also preserves explicit roles");

        const auto unicodeData=root/fs::path(u8"assets-\u4e16\u754c");
        const auto unicodeWorld=unicodeData/fs::path(u8"world-\u4e16\u754c.esm");
        const auto unicodeGround=unicodeData/fs::path(u8"ground-\u00e9\u2014.esp");
        touch(unicodeWorld);touch(unicodeGround);
        const auto unicodeCfg=root/"unicode.cfg";
        {
            std::ofstream text(unicodeCfg,std::ios::binary);
            text<<"data=\""<<utf8(unicodeData)<<"\"\ncontent="<<utf8(unicodeWorld.filename())
                <<"\ngroundcover="<<utf8(unicodeGround.filename())<<'\n';
        }
        const auto decoded=loadOpenMwCfg(unicodeCfg);
        require(decoded.pluginRolesComplete,"ordinary Unicode configuration retains safe role filtering");
        require(decoded.data==std::vector<fs::path>{unicodeData},"configured UTF-8 data directory is decoded as native filesystem path");
        const auto unicodeResolved=resolveOpenMwPluginInputs(decoded);
        require(unicodeResolved.allFiles==std::vector<fs::path>{unicodeWorld,unicodeGround},"configured UTF-8 plugin names resolve without the Windows ANSI code page");
        const auto unicodeSelection=selectWorldInputFiles(unicodeResolved.allFiles,&decoded);
        require(unicodeSelection.worldFiles==std::vector<fs::path>{unicodeWorld}
            &&unicodeSelection.excludedGroundcover==std::vector<fs::path>{unicodeGround},"Unicode config providers retain correct world and groundcover roles");
        const auto unicodeImport=prepareOpenMwImport(unicodeCfg,{});
        require(unicodeImport.loadOrder->get().size()==2
            &&unicodeImport.loadOrder->get()[1]->fileName==utf8(unicodeGround.filename()),"imported Unicode plugin display names remain UTF-8");
        require(unicodeImport.loadOrder->selectWorldInputs().worldFiles==std::vector<fs::path>{unicodeWorld},"Unicode role selection survives import snapshots");

        // These are valid OpenMW role/provider contexts that the old flat
        // importer does not compose. Keep its visible import list unchanged,
        // but never turn incomplete membership into destructive exclusion.
        std::string flat;
        for(const auto& path:config.data)flat+="data=\""+utf8(path)+"\"\n";
        for(const auto& name:config.content)flat+="content="+name+'\n';
        for(const auto& name:config.groundCover)flat+="groundcover="+name+'\n';
        const auto child=root/"child",local=root/"role-local";
        fs::create_directories(child);touch(local/"decorations.esp");
        {std::ofstream childCfg(child/"openmw.cfg");childCfg<<"content=decorations.esp\n";}
        const auto incomplete=[&](const std::string& name,const std::string& text) {
            const auto path=root/(name+".cfg");
            {std::ofstream configText(path,std::ios::binary);configText<<text;}
            const auto parsed=loadOpenMwCfg(path);
            require(!parsed.pluginRolesComplete,(name+": incomplete role context is detected").c_str());
            const auto files=resolveOpenMwPluginInputs(parsed);
            require(files.allFiles==resolveOpenMwPluginPaths(parsed),(name+": legacy import list and order are unchanged").c_str());
            require(files.groundcoverOnlyFiles.empty(),(name+": no unproven exclusive groundcover role").c_str());
            const auto kept=selectWorldInputFiles({world,ground,output},&parsed,{output});
            require(kept.worldFiles==std::vector<fs::path>{world,ground}&&kept.excludedGroundcover.empty(),
                (name+": uncertain selected content remains in world").c_str());
            require(kept.excludedOutputOrTarget==std::vector<fs::path>{output}
                &&kept.placementMetadataFiles==std::vector<fs::path>{output},
                (name+": exact target exclusion remains independent").c_str());
            const auto snapshot=prepareOpenMwImport(path,{});
            require(snapshot.loadOrder->getGroundcoverOnlyFiles().empty(),
                (name+": imported Fix and worker snapshots retain conservative roles").c_str());
        };
        incomplete("chain-content", "config=\""+utf8(child)+"\"\n"+flat);
        incomplete("spaced-chain", flat+"  config = \""+utf8(child)+"\"  \n");
        incomplete("replace-membership", "replace=groundcover\n"+flat);
        incomplete("local-provider", flat+"data-local=\""+utf8(local)+"\"\n");
        incomplete("spaced-content", flat+"  content = decorations.esp  \n");
        incomplete("relative-provider", flat+"data=role-local\n");
        incomplete("token-provider", flat+"data=?userdata?data\n");
        incomplete("quoted-escape-provider", flat+"data=\""+utf8(local)+"&&suffix\"\n");
        incomplete("quoted-trailing-text", flat+"data=\""+utf8(local)+"\" # provider\n");
        incomplete("bom-content", std::string("\xef\xbb\xbf")+"content=decorations.esp\n"+flat);
        const auto benign=root/"benign-options.cfg";
        {std::ofstream text(benign);text<<"  # config=ignored\n# replace=content\n"<<flat<<"fallback-archive=example.bsa\n";}
        const auto benignConfig=loadOpenMwCfg(benign);
        require(benignConfig.pluginRolesComplete
            &&selectWorldInputFiles({world,ground},&benignConfig).excludedGroundcover==std::vector<fs::path>{ground},
            "comments and unrelated asset options do not disable the flat-config fast path");
        require(!loadOpenMwCfg(root/"absent.cfg").pluginRolesComplete,"failed configuration open cannot establish roles");
        require(!loadOpenMwCfg(root).pluginRolesComplete,"configuration read failure cannot establish roles");

        bool cancelled=false;unsigned visits=0;
        try {resolveOpenMwPluginInputs(config,{},[&] {if(++visits==3)throw PluginImportCancelled();});}
        catch(const PluginImportCancelled&) {cancelled=true;}
        require(cancelled,"import cancellation remains responsive while resolving winning paths");
        {
            WriteControl control;WriteControlScope scope(control);control.stop();cancelled=false;
            try {selectWorldInputFiles({world,ground},&config,{output});}
            catch(const WriteCancelled&) {cancelled=true;}
            require(cancelled,"generation Stop interrupts world-input selection before reading plugins");
        }
        require(fs::is_regular_file(world)&&fs::is_regular_file(ground)&&fs::is_regular_file(output),"input selection leaves source, groundcover and output files intact");
        std::cout<<"World input selection regression: "<<checks<<" checks passed\n";
        return 0;
    } catch(const std::exception& error) {
        std::cerr<<"World input selection regression failed after "<<checks<<" checks: "<<error.what()<<'\n';
        return 1;
    }
}
