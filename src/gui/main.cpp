#include <wx/wxprec.h>
#include <wx/wx.h>
#include <wx/msgdlg.h>
#include <exception>

#include "spdlog/async.h"
#include "spdlog/sinks/basic_file_sink.h"
#include "spdlog/sinks/stdout_color_sinks.h"

#include "GUI.h"

#include "Version.h"

class MWGrassApp : public wxApp {
    std::shared_ptr<spdlog::logger> logger = nullptr;
public:
    virtual bool OnInit() {
        spdlog::set_pattern("[%H:%M:%S.%e %L] %v");
        try {
            logger = spdlog::basic_logger_mt<spdlog::async_factory>("async_file_logger", "MWGroundcoverGenLog.txt", true);
        } catch (const spdlog::spdlog_ex& ex) {
            logger = spdlog::stdout_color_mt("console");
            logger->warn("Using fallback logger because: " + std::string(ex.what()));
        }

        logger->info("MW Groundcover Generator - {}", PROJECT_VERSION);

        try {
            GUI *ui = new GUI(nullptr, logger);
            ui->Show();

            ui->SetTitle(ui->GetTitle() + " " + PROJECT_VERSION);
        } catch (const std::exception& e) {
            wxMessageBox(e.what(), wxT("Something went wrong"), wxICON_ERROR | wxOK);
            if (logger) {
                logger->critical("Failed to initialise GUI: {}", e.what());
                logger->flush();
            }
            return false;
        } catch (...) {
            wxMessageBox("Unknown fatal error while starting MW Groundcover Generator", wxT("Something went wrong"), wxICON_ERROR | wxOK);
            if (logger) {
                logger->critical("Failed to initialise GUI: unknown fatal error");
                logger->flush();
            }
            return false;
        }

        return true;
    }

    virtual bool OnExceptionInMainLoop() {
        try {
            throw;
        } catch (const std::exception &e) {
            wxMessageBox(e.what(), wxT("Something went wrong"), wxICON_ERROR | wxOK);

            if (logger) {
                logger->critical("Got exception in main loop: {}", e.what());
                logger->flush();
            }
        } catch (...) {
            wxMessageBox("Unknown fatal error in the GUI event loop", wxT("Something went wrong"), wxICON_ERROR | wxOK);

            if (logger) {
                logger->critical("Got unknown exception in main loop");
                logger->flush();
            }
        }

        // Keep the application open after reporting the error.
        return true;
    }
};

IMPLEMENT_APP(MWGrassApp)