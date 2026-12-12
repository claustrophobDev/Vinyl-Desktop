#pragma once

#include "app/ConnectionController.h"
#include "app/Diagnostics.h"
#include "ui/Actions.h"
#include "ui/Widgets.h"

struct DiagnosticEvent {
    std::wstring time;
    std::wstring text;
};

class DiagnosticsView {
public:
    void select(int action);
    void showConnection() { section_ = ActDiagVpn; }
    float draw(Ui& ui, D2D1_RECT_F area, float scroll, const diagnostics::Report& report,
               const connection::Snapshot& connection, bool vpnResultStale,
               const std::vector<DiagnosticEvent>& events) const;
    void drawPreflight(Ui& ui, D2D1_RECT_F area, const connection::Snapshot& connection, bool tunnel) const;
    static std::wstring copyText(const diagnostics::Report& report, const connection::Snapshot& connection,
                                 bool vpnResultStale, const std::vector<DiagnosticEvent>& events);

private:
    int section_ = ActDiagNetwork;
};
