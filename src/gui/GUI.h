#ifndef __GUI__
#define __GUI__

#define GEN_WORKER_BASE_EVT_ID 60000
#define GEN_WORKER_UPDATE GEN_WORKER_BASE_EVT_ID + 1
#define GEN_WORKER_SUCCESS GEN_WORKER_BASE_EVT_ID + 2
#define GEN_WORKER_FAILURE GEN_WORKER_BASE_EVT_ID + 3

#define REGEN_WORKER_BASE_EVT_ID 70000
#define REGEN_WORKER_UPDATE REGEN_WORKER_BASE_EVT_ID + 1
#define REGEN_WORKER_SUCCESS REGEN_WORKER_BASE_EVT_ID + 2
#define REGEN_WORKER_FAILURE REGEN_WORKER_BASE_EVT_ID + 3

#define FIX_WORKER_BASE_EVT_ID 80000
#define FIX_WORKER_UPDATE FIX_WORKER_BASE_EVT_ID + 1
#define FIX_WORKER_SUCCESS FIX_WORKER_BASE_EVT_ID + 2
#define FIX_WORKER_FAILURE FIX_WORKER_BASE_EVT_ID + 3

#include <filesystem>
#include <thread>
#include "logic/WriteControl.h"
#include <optional>
#include <stdexcept>

#include <wx/msgdlg.h>
#include <wx/timer.h>
#include <boost/algorithm/string/join.hpp>
#include "spdlog/spdlog.h"

#include "logic/LoadOrder.h"
#include "logic/PluginImport.h"
#include "LayoutSeed.h"

#include "GrassGen.h"


/** Implementing GrassGen */
class GUI : public GrassGen {
private:
    constexpr static const char* SETTINGS_FILE = "MWGroundcoverGenSettings.ini";

    std::shared_ptr<spdlog::logger> logger;

    std::filesystem::path morrowindDirectory;
    std::unique_ptr<LoadOrder> loadOrder;
    std::unique_ptr<PluginImportTask> importTask;
    wxTimer importTimer;
    bool closeAfterImport = false;
    bool manualAddAllowed = true;
    int activeWriteWorker = 0;
    std::shared_ptr<WriteControl> writeControl;
    std::thread writeWorker;
    wxTimer writeTimer;
    wxButton* pauseWrite = nullptr;
    wxButton* stopWrite = nullptr;
    wxCheckBox* keepLayoutForRepeats = nullptr;
    LayoutSeedState layoutSeed;
    boost::property_tree::ptree settingsSnapshot;
    bool closeAfterWrite = false;
    wxString lastWriteStatus;
    std::mutex progressMutex;
    std::optional<std::pair<int, std::string>> pendingProgress;
    // Only the writer thread touches its terminal outcome until it exits.
    int workerOutcome = 0;
    std::string workerOutcomeMessage;
    void pollWriteProgress();
    void refreshWriteControls();
    void launchWrite(int baseId, std::function<void()> work);
    void finishWrite();
    void OnThreadCancelled(wxCommandEvent& event);
    void saveSettings();
    unsigned prepareLayoutSeed();
    std::vector<std::pair<wxWindow*, bool>> busyControlStates;
    std::vector<std::string> selectionsBeforeImport;

    bool hasBackgroundWork() const { return importTask != nullptr || activeWriteWorker != 0; }
    bool startImport(PluginImportTask::Work work, const std::string& message, bool preserveSelection = false);
    void setControlsBusy(bool busy);
    void showImportProgress(const PluginImportSnapshot& progress);
    void OnImportTimer(wxTimerEvent& event);

    std::optional<std::string> getRegKey(const char* pos, const char* name);

    std::vector<std::string> getNestedExceptionMessages(const std::exception& e);

protected:
    // Path-based entry points keep file dialogs on the UI thread and allow the
    // same asynchronous workflow to be exercised by the GUI regression harness.
    bool startOpenMwImport(const std::filesystem::path& path = {});
    bool startMorrowindImport(const std::filesystem::path& directory);
    bool startAddPlugins(const std::vector<std::filesystem::path>& paths);
    bool isImportRunning() const { return importTask != nullptr; }
    virtual void showImportError(const wxString& message);

    void sendStatusUpdate(int baseId, int progressPercent, const std::string &message) {
        std::lock_guard lock(progressMutex);
        pendingProgress = std::make_pair(progressPercent, message);
    }

    void sendSuccess(int baseId, const std::string& message) {
        workerOutcome = baseId + 2;
        workerOutcomeMessage = message;
    }

    void sendFailure(int baseId, const std::exception& exception) {
        auto messages = getNestedExceptionMessages(exception);
        auto stringMessage = boost::algorithm::join(messages, "\n");

        logger->error("Saw failure from worker thread:\n{}", stringMessage);
        logger->flush();

        workerOutcome = baseId + 3;
        workerOutcomeMessage = std::move(stringMessage);
    }

    void sendFailure(int baseId, const std::string& message) {
        std::runtime_error exception(message);
        sendFailure(baseId, exception);
    }

    std::pair<wxGauge*, wxButton*> getProgressBarAndButton(const wxEvent& event) {
        switch (event.GetId()) {
            case GEN_WORKER_UPDATE:
            case GEN_WORKER_SUCCESS:
            case GEN_WORKER_FAILURE:
                return std::pair<wxGauge*, wxButton*>(mProgBar, mGenerate);
            case REGEN_WORKER_UPDATE:
            case REGEN_WORKER_SUCCESS:
            case REGEN_WORKER_FAILURE:
                return std::pair<wxGauge*, wxButton*>(regenerateProgressBar, regenerateButton);
            case FIX_WORKER_UPDATE:
            case FIX_WORKER_SUCCESS:
            case FIX_WORKER_FAILURE:
                return std::pair<wxGauge*, wxButton*>(fixProgressBar, fixButton);
        }
        throw std::runtime_error("unknown event id");
    }

    void OnThreadSuccess(wxCommandEvent &event) {
        if (!activeWriteWorker || event.GetId() != activeWriteWorker + 2) return;
        auto barAndButton = getProgressBarAndButton(event);
        barAndButton.first->SetValue(100);
        mStatus->SetStatusText(event.GetString());
        finishWrite();
        if (closeAfterWrite) Close();
    }

    void OnThreadFailure(wxCommandEvent &event) {
        if (!activeWriteWorker || event.GetId() != activeWriteWorker + 3) return;
        auto barAndButton = getProgressBarAndButton(event);
        barAndButton.first->SetValue(0);
        mStatus->SetStatusText("Failed");
        finishWrite();

        wxMessageBox(event.GetString(), wxT("Something went wrong"), wxICON_ERROR | wxOK, this);
        if (closeAfterWrite) Close();
    }

    // Handlers for GrassGen events.
    void OnSetMorrowindLocationPress( wxCommandEvent& event ) override;
    void OnImportPress(wxCommandEvent &event) override;
    void OnImportOpenMwPress(wxCommandEvent &event) override;

    void OnAddPress(wxCommandEvent &event) override;

    void OnRemovePress(wxCommandEvent &event) override;
    void OnResetPress(wxCommandEvent &event) override;

    void OnModListSelect(wxCommandEvent &event) override {
        wxArrayInt selections;
        mModList->GetSelections(selections);
        bool hasSelection = !hasBackgroundWork() && !selections.empty();

        mRemove->Enable(hasSelection);

        regenerateSetTargetButton->Enable(hasSelection);
        regenerateAddBasePluginButton->Enable(hasSelection);

        fixSetTargetButton->Enable(hasSelection);
    }

    void OnGenPress(wxCommandEvent &event) override;

    void OnRegenerateSetTarget( wxCommandEvent& event ) override {
        if (hasBackgroundWork()) return;
        wxArrayInt selections;
        mModList->GetSelections(selections);
        if (selections.empty()) {
            wxMessageBox("Nothing selected in the data file list", wxT("Something went wrong"), wxICON_ERROR);
            return;
        } else if (selections.size() > 1) {
            wxMessageBox("Multiple items selected in the data file list. Only one can be a target", wxT("Something went wrong"), wxICON_ERROR);
            return;
        }

        auto& path = loadOrder->get().at(selections[0])->path;
        auto output = path.parent_path() / fs::path(path.filename().stem().string() + "Patched" + path.filename().extension().string());

        regenerateTargetPicker->SetPath(path.string());
        regenerateOutputPicker->SetPath(output.string());
    }

    void OnRegenerateBasePluginSelect(wxCommandEvent &event) override {
        wxArrayInt selections;
        regenerateBasePlugins->GetSelections(selections);
        bool hasSelection = !hasBackgroundWork() && !selections.empty();

        regenerateRemoveBaseButton->Enable(hasSelection);
    }

    void OnRegenerateAddToList( wxCommandEvent& event ) override {
        if (hasBackgroundWork()) return;
        wxArrayInt selections;
        mModList->GetSelections(selections);

        for (const auto& idx: selections) {
            auto plugin = mModList->GetString(idx);
            if (regenerateBasePlugins->FindString(plugin) == -1) {
                regenerateBasePlugins->Append(plugin);
            }
        }
    }

    void OnRegenerateRemoveFromList( wxCommandEvent& event ) override {
        if (hasBackgroundWork()) return;
        wxArrayInt selections;
        regenerateBasePlugins->GetSelections(selections);

        // sort by descending index
        selections.Sort([](int* a, int* b) {
            if (*a > *b) { return -1; }
            else if (*a < *b) { return 1; }
            else { return 0; }
        });

        for (const auto& idx: selections) {
            regenerateBasePlugins->Delete(idx);
        }

        // an empty list or removing a selected item (and hence deselecting) doesn't trigger this event handler
        OnRegenerateBasePluginSelect(event);
    }

    void OnRegenerateStart( wxCommandEvent& event ) override;

    void OnFixSetTarget( wxCommandEvent& event ) override {
        if (hasBackgroundWork()) return;
        wxArrayInt selections;
        mModList->GetSelections(selections);
        if (selections.empty()) {
            wxMessageBox("Nothing selected in the data file list", wxT("Something went wrong"), wxICON_ERROR);
            return;
        } else if (selections.size() > 1) {
            wxMessageBox("Multiple items selected in the data file list. Only one can be a target", wxT("Something went wrong"), wxICON_ERROR);
            return;
        }

        auto& path = loadOrder->get().at(selections[0])->path;
        auto output = path.parent_path() / fs::path(path.filename().stem().string() + "Patched" + path.filename().extension().string());

        fixTargetPicker->SetPath(path.string());
        fixOutputPicker->SetPath(output.string());
    }

    void OnFixStart( wxCommandEvent& event ) override;

    void OnClose(wxCloseEvent& event) override;

DECLARE_EVENT_TABLE()

public:
    /** Constructor */
    GUI(wxWindow *parent, std::shared_ptr<spdlog::logger> logger);
    ~GUI() override;
};

#endif // __GUI__
