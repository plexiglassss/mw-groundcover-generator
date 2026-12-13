
#include "GUI.h"
#include <vector>
#include <thread>
#include <filesystem>
#include <stdexcept>
#include <algorithm>
#include <ctime>

#if defined(WIN32) || defined(_WIN32) || defined(__WIN32) && !defined(__CYGWIN__)
#include <windows.h>
#endif

#include <wx/msgdlg.h>
#include <wx/wupdlock.h>

#include <boost/property_tree/ini_parser.hpp>

#include "logic/GameConfiguration.h"
#include "logic/FixPosition.h"
#include "logic/Generator.h"

namespace fs = std::filesystem;


BEGIN_EVENT_TABLE(GUI, wxFrame)
                EVT_MENU(GEN_WORKER_SUCCESS, GUI::OnThreadSuccess)
                EVT_MENU(GEN_WORKER_FAILURE, GUI::OnThreadFailure)

                EVT_MENU(REGEN_WORKER_SUCCESS, GUI::OnThreadSuccess)
                EVT_MENU(REGEN_WORKER_FAILURE, GUI::OnThreadFailure)

                EVT_MENU(FIX_WORKER_SUCCESS, GUI::OnThreadSuccess)
                EVT_MENU(FIX_WORKER_FAILURE, GUI::OnThreadFailure)
                EVT_MENU(GEN_WORKER_BASE_EVT_ID + 4, GUI::OnThreadCancelled)
                EVT_MENU(REGEN_WORKER_BASE_EVT_ID + 4, GUI::OnThreadCancelled)
                EVT_MENU(FIX_WORKER_BASE_EVT_ID + 4, GUI::OnThreadCancelled)
END_EVENT_TABLE()

GUI::GUI(wxWindow *parent, std::shared_ptr<spdlog::logger> logger) : GrassGen(parent), logger(logger), loadOrder(std::unique_ptr<LastModifiedLoadOrder>(new LastModifiedLoadOrder())), importTimer(this), writeTimer(this) {
    // A shared control row remains accessible when switching operation tabs.
    auto* original = GetSizer();
    SetSizer(nullptr, false);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(original, 1, wxEXPAND);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    keepLayoutForRepeats = new wxCheckBox(this, wxID_ANY, "Keep layout for faster repeats");
    keepLayoutForRepeats->SetValue(true);
    keepLayoutForRepeats->SetToolTip("Keep the same grass layout for Generate and Regenerate, including after restarting, so unchanged areas can be reused. Uncheck for a new layout on each run.");
    row->Add(keepLayoutForRepeats, 0, wxALL | wxALIGN_CENTER_VERTICAL, 5);
    row->AddStretchSpacer();
    pauseWrite = new wxButton(this, wxID_ANY, "Pause");
    stopWrite = new wxButton(this, wxID_ANY, "Stop");
    row->Add(pauseWrite, 0, wxALL, 5);
    row->Add(stopWrite, 0, wxALL, 5);
    outer->Add(row, 0, wxEXPAND);
    SetSizer(outer);
    pauseWrite->SetToolTip("Pause or resume the current generation, regeneration or fix operation");
    stopWrite->SetToolTip("Cancel the current operation without replacing its output");
    pauseWrite->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (writeControl) writeControl->togglePause();
        refreshWriteControls();
    });
    stopWrite->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (writeControl) writeControl->stop();
        refreshWriteControls();
    });
    keepLayoutForRepeats->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
        if (!hasBackgroundWork()) saveSettings();
    });
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { pollWriteProgress(); }, writeTimer.GetId());
    refreshWriteControls();
    Layout();
    Bind(wxEVT_TIMER, &GUI::OnImportTimer, this, importTimer.GetId());
    try {
        boost::property_tree::ini_parser::read_ini(SETTINGS_FILE, settingsSnapshot);
    } catch (boost::property_tree::ini_parser_error& e) {
        logger->error("Failed to read ini, got error: {}", e.what());
    }

    layoutSeed = LayoutSeedState::fromSettings(settingsSnapshot);
    keepLayoutForRepeats->SetValue(layoutSeed.keepLayout);
    const auto& settings = settingsSnapshot;
    auto morrowindDirFromSettings = settings.get_optional<std::string>("General.MorrowindDirectory");
    if (morrowindDirFromSettings.has_value() && !morrowindDirFromSettings.get().empty() && fs::exists(fs::path(morrowindDirFromSettings.value()))) {
        morrowindDirectory = fs::path(morrowindDirFromSettings.value());
    } else {
        const std::pair<const char*, const char*> registryPaths[] = {
                std::pair(R"(Software\Bethesda Softworks\Morrowind)", "Installed Path"),
                std::pair(R"(Software\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 22320)", "InstallLocation"),
                std::pair(R"(Software\GOG.com\Games\1440163901)", "path"),
                std::pair(R"(Software\GOG.com\Games\1435828767)", "path"),
        };
        for (const auto& registryPath: registryPaths) {
            const auto standardKey = getRegKey(registryPath.first, registryPath.second);
            if (standardKey.has_value()) {
                const auto gamePath = fs::path(standardKey.value());
                if (fs::exists(gamePath) && fs::is_directory(gamePath)) {
                    logger->info(R"(Found Morrowind at "{}" from ini "{}")", gamePath.string(), standardKey.value());
                    morrowindDirectory = gamePath;
                    break;
                }
            }
        }
    }

    if (!morrowindDirectory.empty()) {
        mOutputFile->SetPath((morrowindDirectory / "Data Files" / "Grass.esp").string());
    }

    auto genConfigLocation = settings.get_optional<std::string>("Generate.Configuration");
    if (genConfigLocation.has_value() && fs::exists(fs::path(genConfigLocation.value()))) {
        mIniLoc->SetPath(genConfigLocation.value());
    }
    auto genConfig = settings.get_optional<std::string>("Generate.Output");
    if (genConfig.has_value()) {
        mOutputFile->SetPath(genConfig.value());
    }

    auto regenConfig = settings.get_optional<std::string>("Regenerate.Configuration");
    if (regenConfig.has_value() && fs::exists(fs::path(regenConfig.value()))) {
        regenerateConfigurationPicker->SetPath(regenConfig.value());
    }

}

void GUI::saveSettings() {
    try {
        // Update known fields in the loaded tree so additional settings survive.
        settingsSnapshot.put("Generate.Configuration", mIniLoc->GetPath().utf8_string());
        settingsSnapshot.put("Generate.Output", mOutputFile->GetPath().utf8_string());
        settingsSnapshot.put("Regenerate.Configuration", regenerateConfigurationPicker->GetPath().utf8_string());
        if (!morrowindDirectory.empty())
            settingsSnapshot.put("General.MorrowindDirectory", morrowindDirectory.string());
        layoutSeed.keepLayout = keepLayoutForRepeats->GetValue();
        layoutSeed.updateSettings(settingsSnapshot);
        saveGuiSettings(SETTINGS_FILE, settingsSnapshot);
    } catch (const std::exception& error) {
        logger->error("Could not save generator settings; this session can continue: {}", error.what());
    }
}

unsigned GUI::prepareLayoutSeed() {
    layoutSeed.keepLayout = keepLayoutForRepeats->GetValue();
    const auto seed = layoutSeed.chooseSeed(static_cast<unsigned>(std::time(nullptr)));
    // Save before starting the worker, including runs later stopped by the user.
    // A write failure still leaves this session's in-memory seed available.
    saveSettings();
    return seed;
}

void GUI::pollWriteProgress() {
    if (!activeWriteWorker) return;
    std::optional<std::pair<int, std::string>> progress;
    {
        std::lock_guard lock(progressMutex);
        progress.swap(pendingProgress);
    }
    if (progress) {
        auto* gauge = activeWriteWorker == GEN_WORKER_BASE_EVT_ID ? mProgBar :
            activeWriteWorker == REGEN_WORKER_BASE_EVT_ID ? regenerateProgressBar : fixProgressBar;
        gauge->SetValue(std::clamp(progress->first, 0, 100));
        lastWriteStatus = wxString::FromUTF8(progress->second.c_str());
    }
    refreshWriteControls();
}

void GUI::refreshWriteControls() {
    using S = WriteControl::State;
    const auto state = writeControl ? writeControl->state() : S::Running;
    const bool controllable = writeControl && state != S::Stopping && state != S::Committing;
    if (pauseWrite->IsEnabled() != controllable) pauseWrite->Enable(controllable);
    if (stopWrite->IsEnabled() != controllable) stopWrite->Enable(controllable);
    const wxString label = state == S::Pausing || state == S::Paused ? "Resume" : "Pause";
    if (pauseWrite->GetLabel() != label) pauseWrite->SetLabel(label);
    if (!writeControl) return;
    switch (state) {
        case S::Running: mStatus->SetStatusText(lastWriteStatus); break;
        case S::Pausing: mStatus->SetStatusText("Pausing..."); break;
        case S::Paused: mStatus->SetStatusText(wxString("Paused - ") + lastWriteStatus); break;
        case S::Stopping: mStatus->SetStatusText("Stopping - preserving existing output..."); break;
        case S::Committing: mStatus->SetStatusText("Finishing - committing completed output..."); break;
    }
}

void GUI::launchWrite(int baseId, std::function<void()> work) {
    auto control = std::make_shared<WriteControl>();
    writeControl = control;
    activeWriteWorker = baseId;
    closeAfterWrite = false;
    lastWriteStatus = "Starting...";
    pendingProgress.reset();
    workerOutcome = 0;
    workerOutcomeMessage.clear();
    auto* gauge = baseId == GEN_WORKER_BASE_EVT_ID ? mProgBar :
        baseId == REGEN_WORKER_BASE_EVT_ID ? regenerateProgressBar : fixProgressBar;
    gauge->SetValue(0);
    setControlsBusy(true);
    refreshWriteControls();
    try {
        writeWorker = std::thread([this, baseId, control, work = std::move(work)] {
            WriteControlScope scope(*control);
            try {
                writeCheckpoint();
                work();
            } catch (const WriteCancelled&) {
                logger->info("Operation stopped by user; output not replaced");
                workerOutcome = baseId + 4;
                workerOutcomeMessage.clear();
            } catch (const std::exception& e) {
                sendFailure(baseId, e);
            } catch (...) {
                sendFailure(baseId, "Unknown fatal error in write operation");
            }
            if (workerOutcome == 0) sendFailure(baseId, "Worker returned without a result");
            // Report completion only after generation and its local data have unwound.
            wxCommandEvent event(wxEVT_COMMAND_MENU_SELECTED, workerOutcome);
            event.SetString(wxString::FromUTF8(workerOutcomeMessage.c_str()));
            wxPostEvent(this, event);
        });
        writeTimer.Start(100);
    } catch (const std::exception& e) {
        control->stop();
        finishWrite();
        mStatus->SetStatusText("Failed to start operation");
        wxMessageBox(e.what(), "Something went wrong", wxICON_ERROR | wxOK, this);
    }
}

void GUI::finishWrite() {
    writeTimer.Stop();
    if (writeWorker.joinable()) writeWorker.join();
    writeControl.reset();
    activeWriteWorker = 0;
    setControlsBusy(false);
    refreshWriteControls();
}

void GUI::OnThreadCancelled(wxCommandEvent& event) {
    if (!activeWriteWorker || activeWriteWorker + 4 != event.GetId()) return;
    const int base = activeWriteWorker;
    auto* gauge = base == GEN_WORKER_BASE_EVT_ID ? mProgBar :
        base == REGEN_WORKER_BASE_EVT_ID ? regenerateProgressBar : fixProgressBar;
    gauge->SetValue(0);
    finishWrite();
    mStatus->SetStatusText("Stopped - existing output preserved");
    if (closeAfterWrite) Close();
}

GUI::~GUI() {
    writeTimer.Stop();
    if (writeControl) writeControl->stop();
    if (writeWorker.joinable()) writeWorker.join();
    importTimer.Stop();
    Unbind(wxEVT_TIMER, &GUI::OnImportTimer, this, importTimer.GetId());
    // The read-only task never owns a window pointer. Forced destruction can
    // abandon its cancelled shared state without a callback into this frame.
    importTask.reset();
}

void GUI::setControlsBusy(bool busy) {
    if (busy) {
        if (!busyControlStates.empty()) return;
        const std::vector<wxWindow*> controls{
            mImport, mImportOpenMW, mAddPluginFromFile, mRemove, mReset, mMorrowindLocation, mModList,
            mIniLoc, mOutputFile, mGenerate, regenerateConfigurationPicker, regenerateSetTargetButton,
            regenerateTargetPicker, regenerateOutputPicker, regenerateAddBasePluginButton,
            regenerateRemoveBaseButton, regenerateBasePlugins, regenerateIfEmpty,
            regenerateIfFloatingCheckbox, regenerateButton, fixSetTargetButton, fixTargetPicker,
            fixOutputPicker, fixOptions, fixButton, keepLayoutForRepeats
        };
        for (auto* control : controls) {
            busyControlStates.emplace_back(control, control->IsEnabled());
            control->Enable(false);
        }
    } else {
        for (const auto& [control, enabled] : busyControlStates) control->Enable(enabled);
        busyControlStates.clear();
        mAddPluginFromFile->Enable(manualAddAllowed && !hasBackgroundWork());
        wxCommandEvent selectionEvent;
        OnModListSelect(selectionEvent);
        OnRegenerateBasePluginSelect(selectionEvent);
    }
}

void GUI::showImportProgress(const PluginImportSnapshot& progress) {
    // The existing gauges remain visible whichever operation tab is selected.
    for (auto* bar : {mProgBar, regenerateProgressBar, fixProgressBar}) {
        if (progress.total == 0) bar->Pulse();
        else bar->SetValue(static_cast<int>(100.0 * std::min(progress.completed, progress.total) / progress.total));
    }
    if (closeAfterImport) {
        mStatus->SetStatusText("Cancelling import before closing...");
    } else if (!progress.message.empty()) {
        auto message = progress.message;
        if (progress.total != 0)
            message += " (" + std::to_string(progress.completed) + "/" + std::to_string(progress.total) + ")";
        mStatus->SetStatusText(message);
    }
}

void GUI::showImportError(const wxString& message) {
    wxMessageBox(message, "Could not import plugins", wxICON_ERROR | wxOK, this);
}

bool GUI::startImport(PluginImportTask::Work work, const std::string& message, bool preserveSelection) {
    if (hasBackgroundWork()) return false;
    selectionsBeforeImport.clear();
    if (preserveSelection) {
        wxArrayInt selections;
        mModList->GetSelections(selections);
        for (const auto index : selections) selectionsBeforeImport.push_back(mModList->GetString(index).utf8_string());
    }
    setControlsBusy(true);
    for (auto* bar : {mProgBar, regenerateProgressBar, fixProgressBar}) {
        bar->SetValue(0);
        bar->Pulse();
    }
    mStatus->SetStatusText(message);
    try {
        logger->info("{}", message);
        importTask = std::make_unique<PluginImportTask>(std::move(work));
        if (!importTimer.Start(80)) throw std::runtime_error("Could not start the import progress timer");
        return true;
    } catch (const std::exception& error) {
        importTask.reset();
        setControlsBusy(false);
        for (auto* bar : {mProgBar, regenerateProgressBar, fixProgressBar}) bar->SetValue(0);
        mStatus->SetStatusText("Import could not start; existing plugin list kept");
        logger->error("Could not start plugin import: {}", error.what());
        showImportError(error.what());
        return false;
    }
}

bool GUI::startOpenMwImport(const std::filesystem::path& path) {
    return startImport([path](const PluginImportCallbacks& callbacks) {
        return prepareOpenMwImport(path, callbacks);
    }, "Importing plugins from OpenMW...");
}

bool GUI::startMorrowindImport(const std::filesystem::path& directory) {
    return startImport([directory](const PluginImportCallbacks& callbacks) {
        return prepareMorrowindImport(directory, callbacks);
    }, "Importing plugins from Morrowind.ini...");
}

bool GUI::startAddPlugins(const std::vector<std::filesystem::path>& paths) {
    if (hasBackgroundWork() || !manualAddAllowed || paths.empty()) return false;
    // Clone cached descriptors without re-reading old files or altering their
    // timestamps/order. Shared ownership makes the single-use Work copyable;
    // only the worker consumes the independent clone, never the live GUI list.
    auto copy = std::make_shared<std::unique_ptr<LoadOrder>>(loadOrder->clone());
    return startImport([copy, paths](const PluginImportCallbacks& callbacks) {
        return preparePluginAddition(std::move(*copy), paths, callbacks);
    }, "Reading selected plugin files...", true);
}

void GUI::OnImportTimer(wxTimerEvent& event) {
    if (!importTask) return;
    const auto progress = importTask->snapshot();
    if (!progress.finished) {
        showImportProgress(progress);
        return;
    }
    importTimer.Stop();
    auto result = importTask->takeResult();
    importTask.reset();
    if (closeAfterImport) {
        // A close request discards even a result that finished just before the
        // request. No partial or cancelled import replaces the user's list.
        closeAfterImport = false;
        setControlsBusy(false);
        Close();
        return;
    }
    if (!progress.error.empty()) {
        setControlsBusy(false);
        for (auto* bar : {mProgBar, regenerateProgressBar, fixProgressBar}) bar->SetValue(0);
        mStatus->SetStatusText("Import failed; existing plugin list kept");
        logger->error("Plugin import failed:\n{}", progress.error);
        logger->flush();
        showImportError(progress.error);
        return;
    }
    if (progress.cancelled || !result.has_value()) {
        setControlsBusy(false);
        for (auto* bar : {mProgBar, regenerateProgressBar, fixProgressBar}) bar->SetValue(0);
        mStatus->SetStatusText("Import cancelled; existing plugin list kept");
        return;
    }
    if (result->requestConfig != ImportConfigSelection::None) {
        setControlsBusy(false);
        for (auto* bar : {mProgBar, regenerateProgressBar, fixProgressBar}) bar->SetValue(0);
        mStatus->SetStatusText(result->message);
        if (result->requestConfig == ImportConfigSelection::OpenMW) {
            wxFileDialog dialog(this, "Select your OpenMW openmw.cfg", wxEmptyString, wxEmptyString,
                _("OpenMW openmw.cfg (*.cfg)|*.cfg|"), wxFD_OPEN);
            if (dialog.ShowModal() == wxID_OK) startOpenMwImport(dialog.GetPath().utf8_string());
            else mStatus->SetStatusText("Import cancelled; existing plugin list kept");
        } else {
            wxFileDialog dialog(this, "Select your Morrowind ini file", wxEmptyString, wxEmptyString,
                _("Morrowind ini file (*.ini)|*.ini|"), wxFD_OPEN);
            if (dialog.ShowModal() == wxID_OK) {
                morrowindDirectory = fs::path(dialog.GetPath().utf8_string()).parent_path();
                startMorrowindImport(morrowindDirectory);
            } else mStatus->SetStatusText("Import cancelled; existing plugin list kept");
        }
        return;
    }

    wxArrayString names;
    names.Alloc(result->loadOrder->get().size());
    for (const auto& item : result->loadOrder->get()) names.Add(item->fileName);
    {
        wxWindowUpdateLocker lock(mModList);
        mModList->Set(names); // One UI-thread batch instead of thousands of repainting Appends.
        loadOrder = std::move(result->loadOrder);
        manualAddAllowed = result->allowManualAdd;
        for (const auto& name : selectionsBeforeImport) {
            const auto index = mModList->FindString(name);
            if (index != wxNOT_FOUND) mModList->SetSelection(index);
        }
    }
    selectionsBeforeImport.clear();
    setControlsBusy(false);
    for (auto* bar : {mProgBar, regenerateProgressBar, fixProgressBar}) bar->SetValue(100);
    mStatus->SetStatusText(result->message);
    logger->info("{}", result->message);
}

void GUI::OnClose(wxCloseEvent& event) {
    if (importTask) {
        importTask->cancel();
        if (event.CanVeto()) {
            closeAfterImport = true;
            mStatus->SetStatusText("Cancelling import before closing...");
            event.Veto();
            return;
        }
    }
    if (activeWriteWorker != 0 && event.CanVeto()) {
        closeAfterWrite = true;
        writeControl->stop();
        refreshWriteControls();
        event.Veto();
        return;
    }
    saveSettings();

    try {
        logger->flush();
    } catch (std::exception& e) {

    }

    event.Skip();
}

void GUI::OnSetMorrowindLocationPress(wxCommandEvent &event) {
    if (hasBackgroundWork()) return;
    auto dialog = wxFileDialog(
            this,
            "Select your Morrowind ini file",
            wxEmptyString,
            wxEmptyString,
            _("Morrowind ini file (*.ini)|*.ini|"),
            wxFD_OPEN
    );
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }
    morrowindDirectory = fs::path(dialog.GetPath().utf8_string()).parent_path();
    logger->info("Set Morrowind directory to {}", morrowindDirectory.string());
}

void GUI::OnImportPress(wxCommandEvent &event) {
    startMorrowindImport(morrowindDirectory);
}

void GUI::OnImportOpenMwPress(wxCommandEvent &event) {
    startOpenMwImport();
}

void GUI::OnAddPress(wxCommandEvent &event) {
    if (hasBackgroundWork() || !manualAddAllowed) return;
    auto dialog = wxFileDialog(
            this,
            wxASCII_STR(wxFileSelectorPromptStr),
            morrowindDirectory.string(),
            wxEmptyString,
            _("Morrowind plugin files (*.esp, *.esm, *.omwaddon)|*.esp;*.esm;*.omwaddon|"),
            wxFD_OPEN | wxFD_MULTIPLE
    );
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }

    wxArrayString paths;
    dialog.GetPaths(paths);

    std::vector<std::filesystem::path> fsPaths;
    for (const auto &s: paths) {
        fsPaths.push_back(s.utf8_string());
    }
    startAddPlugins(fsPaths);
}

void GUI::OnRemovePress(wxCommandEvent &event) {
    if (hasBackgroundWork()) return;
    wxArrayInt selections;
    mModList->GetSelections(selections);

    // sort by descending index
    selections.Sort([](int* a, int* b) {
        if (*a > *b) { return -1; }
        else if (*a < *b) { return 1; }
        else { return 0; }
    });

    for (const auto& sel: selections) {
        loadOrder->remove(mModList->GetString(sel).utf8_string());
        mModList->Delete(sel);
    }
    if (mModList->GetCount() != loadOrder->get().size()) { throw std::runtime_error("Internal error: load order and mod list are out of sync"); }

    // an empty list or removing a selected item (and hence deselecting) doesn't trigger this event handler
    OnModListSelect(event);
}

void GUI::OnResetPress(wxCommandEvent &event) {
    if (hasBackgroundWork()) return;
    loadOrder = std::unique_ptr<LoadOrder>(new LastModifiedLoadOrder());
    manualAddAllowed = true;
    mAddPluginFromFile->Enable();
    mModList->Clear();
    if (mModList->GetCount() != loadOrder->get().size()) { throw std::runtime_error("Internal error: load order and mod list are out of sync"); }

    // clearing the mod list (and hence deselecting) doesn't trigger this event handler
    OnModListSelect(event);
}


void GUI::OnGenPress(wxCommandEvent &event) {
    if (hasBackgroundWork()) return;
    std::vector<fs::path> files;
    for (const auto &item: loadOrder->get()) {
        files.push_back(item->path);
    }

    if (files.empty()) {
        wxMessageBox("There are no data files", wxT("Something went wrong"), wxICON_ERROR);
        return;
    }

    fs::path iniPath = fs::absolute(fs::path(mIniLoc->GetPath().utf8_string()));
    if (!fs::exists(iniPath)) {
        wxMessageBox("Settings (ini) path " + iniPath.string() + " doesn't exist", wxT("Something went wrong"),
                     wxICON_ERROR);
        return;
    }

    fs::path outPath = fs::absolute(mOutputFile->GetPath().utf8_string());
    if (!fs::exists(outPath.parent_path())) {
        wxMessageBox("Output path directory " + outPath.parent_path().string() +
                     " doesn't exist. Did you set it correctly?", wxT("Something went wrong"), wxICON_ERROR);
        return;
    }

    const auto openMwConfig = loadOrder->getSourceConfig();
    const auto randomSeed = prepareLayoutSeed();
    launchWrite(GEN_WORKER_BASE_EVT_ID, [=, this] {
            Generator generator(
                    logger,
                    [&](int progress, const std::string& message) { return this->sendStatusUpdate(GEN_WORKER_BASE_EVT_ID, progress, message); },
                    [&](const std::string& message) { return this->sendSuccess(GEN_WORKER_BASE_EVT_ID, message); },
                    [&](const std::exception& exception) { return this->sendFailure(GEN_WORKER_BASE_EVT_ID, exception); },
                    iniPath,
                    files,
                    outPath,
                    randomSeed, openMwConfig);
            generator.generate();
    });
}

void GUI::OnRegenerateStart(wxCommandEvent &event) {
    if (hasBackgroundWork()) return;
    std::vector<fs::path> files;
    for (const auto &item: loadOrder->get()) {
        files.push_back(item->path);
    }

    fs::path iniPath = fs::absolute(fs::path(regenerateConfigurationPicker->GetPath().utf8_string()));
    if (!fs::exists(iniPath)) {
        wxMessageBox("Settings (ini) path " + iniPath.string() + " doesn't exist", wxT("Something went wrong"),
                     wxICON_ERROR);
        return;
    }

    if (regenerateTargetPicker->GetPath().empty()) {
        wxMessageBox("Target not set", wxT("Something went wrong"), wxICON_ERROR);
        return;
    }

    if (regenerateOutputPicker->GetPath().empty()) {
        wxMessageBox("Output not set", wxT("Something went wrong"), wxICON_ERROR);
        return;
    }

    if (!fs::exists(fs::path(regenerateTargetPicker->GetPath().utf8_string()))) {
        wxMessageBox(fmt::format("Target file ({}) does not exist", regenerateTargetPicker->GetPath().utf8_string()), wxT("Something went wrong"), wxICON_ERROR);
        return;
    }

    auto plugin = fs::path(regenerateTargetPicker->GetPath().utf8_string());
    auto output = fs::path(regenerateOutputPicker->GetPath().utf8_string());;

    if (fs::exists(output)) {
        auto dialog = wxMessageDialog(
                this,
                "Output file already exists. Overwrite?",
                "Overwrite existing file",
                wxOK | wxCANCEL
        );
        if (dialog.ShowModal() != wxID_OK) {
            return;
        }
    }

    RegenerateOptions regenerateOptions;
    for (size_t i = 0; i < regenerateBasePlugins->GetCount(); ++i ){
        regenerateOptions.basePlugins.insert(regenerateBasePlugins->GetString(i).utf8_string());
    }
    regenerateOptions.regenerateIfFloatingGroundcover = regenerateIfFloatingCheckbox->GetValue();
    regenerateOptions.regenerateWhenEmpty = regenerateIfEmpty->GetValue();

    const auto openMwConfig = loadOrder->getSourceConfig();
    const auto randomSeed = prepareLayoutSeed();
    launchWrite(REGEN_WORKER_BASE_EVT_ID, [=, this] {
            Generator generator(
                    logger,
                    [&](int progress, const std::string& message) { return this->sendStatusUpdate(REGEN_WORKER_BASE_EVT_ID, progress, message); },
                    [&](const std::string& message) { return this->sendSuccess(REGEN_WORKER_BASE_EVT_ID, message); },
                    [&](const std::exception& exception) { return this->sendFailure(REGEN_WORKER_BASE_EVT_ID, exception); },
                    iniPath,
                    files,
                    output,
                    randomSeed, openMwConfig);
            generator.generateFromExisting(plugin, regenerateOptions);
    });
}


void GUI::OnFixStart( wxCommandEvent& event ) {
    if (hasBackgroundWork()) return;
    std::vector<fs::path> files;
    for (const auto &item: loadOrder->get()) {
        files.push_back(item->path);
    }

    if (fixTargetPicker->GetPath().empty()) {
        wxMessageBox("Target not set", wxT("Something went wrong"), wxICON_ERROR);
        return;
    }

    if (fixOutputPicker->GetPath().empty()) {
        wxMessageBox("Output not set", wxT("Something went wrong"), wxICON_ERROR);
        return;
    }

    if (!fs::exists(fs::path(fixTargetPicker->GetPath().utf8_string()))) {
        wxMessageBox(fmt::format("Target file ({}) does not exist", fixTargetPicker->GetPath().utf8_string()), wxT("Something went wrong"), wxICON_ERROR);
        return;
    }

    auto operationIsDelete = fixOptions->GetSelection() == 1;

    auto plugin = fs::path(fixTargetPicker->GetPath().utf8_string());
    auto output = fs::path(fixOutputPicker->GetPath().utf8_string());;

    if (fs::exists(output)) {
        auto dialog = wxMessageDialog(
                this,
                "Output file already exists. Overwrite?",
                "Overwrite existing file",
                wxOK | wxCANCEL
        );
        if (dialog.ShowModal() != wxID_OK) {
            return;
        }
    }

    // Snapshot imported roles for the worker. Filesystem identity checks can
    // be slow on a large installation, so keep them inside WriteControl.
    const auto groundcoverOnlyFiles = loadOrder->getGroundcoverOnlyFiles();
    launchWrite(FIX_WORKER_BASE_EVT_ID, [=, this] {
            sendStatusUpdate(FIX_WORKER_BASE_EVT_ID, 0, "Selecting world plugins for position repair");
            const auto worldFiles = selectWorldInputFiles(files, groundcoverOnlyFiles, {plugin, output}).worldFiles;
            if (worldFiles.empty())
                throw std::runtime_error("No world plugins are selected for terrain-based position repair.");
            PositionUpdater positionUpdater(
                    logger,
                    [&](int progress, const std::string& message) { return this->sendStatusUpdate(FIX_WORKER_BASE_EVT_ID, progress, message); },
                    [&](const std::string& message) { return this->sendSuccess(FIX_WORKER_BASE_EVT_ID, message); },
                    [&](const std::exception& exception) { return this->sendFailure(FIX_WORKER_BASE_EVT_ID, exception); },
                    worldFiles,
                    plugin,
                    output
            );

            positionUpdater.fix(operationIsDelete);
    });
}

std::optional<std::string> GUI::getRegKey(const char* pos, const char* name) {
#if (defined(WIN32) || defined(_WIN32) || defined(__WIN32) && !defined(__CYGWIN__))
    char value[8192];
    DWORD bufferSize = sizeof(value);
    int result = RegGetValueA(HKEY_LOCAL_MACHINE, pos, name, RRF_RT_REG_SZ, nullptr, value, &bufferSize);
    if ( result == ERROR_SUCCESS ){
        std::string strValue = std::string(value);
        if (!strValue.empty()) {
            return strValue;
        }
    }
    return std::nullopt;
#else
    return std::nullopt;
#endif
}

std::vector<std::string> GUI::getNestedExceptionMessages(const std::exception& e) {
    std::vector<std::string> messages;
    messages.push_back(e.what());
    try {
        std::rethrow_if_nested(e);
    } catch(const std::exception& ne) {
        auto subMessages = getNestedExceptionMessages(ne);
        messages.insert(messages.end(), subMessages.begin(), subMessages.end());
    } catch(...) {

    }
    return messages;
}
