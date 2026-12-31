#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>

#include <string>
#include <vector>
#include <thread>
#include <atomic>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comdlg32.lib")

// Control IDs
enum ControlId {
    IDC_TAB = 1001,
    IDC_BTN_START,
    IDC_BTN_STOP,
    IDC_PROGRESS,

    // Basic Tab
    IDC_TXT_PATH = 2001,
    IDC_BTN_BROWSE,
    IDC_TXT_DEST,
    IDC_BTN_DEST_BROWSE,
    IDC_RB_NORMAL,
    IDC_RB_LIST,
    IDC_RB_LIST_ALL,
    IDC_RB_LIST_ENTRIES,
    IDC_RB_TREE,
    IDC_TXT_FILTER,
    IDC_TXT_PARTIAL,
    IDC_TXT_PATHS_FILE,
    IDC_BTN_PATHS_BROWSE,
    IDC_CHK_ALL,
    IDC_CHK_SEPARATE,
    IDC_CHK_SKIP,
    IDC_CHK_QUIET,
    IDC_CHK_DRY_RUN,

    // Advanced Tab
    IDC_TXT_MANUAL = 3001,
    IDC_TXT_LOG,

    // HashFS Tab
    IDC_CHK_DEEP = 4001,
    IDC_CHK_RAW,
    IDC_CHK_TABLE_AT_END,
    IDC_TXT_SALT,
    IDC_TXT_ADDITIONAL_FILE,
    IDC_BTN_ADDITIONAL_BROWSE
};

// Custom messages
#define WM_APPEND_LOG     (WM_APP + 1)
#define WM_PROCESS_DONE   (WM_APP + 2)

// Globals
static HINSTANCE g_hInst = nullptr;
static HWND g_hMain = nullptr;
static HWND g_hTab = nullptr;
static HWND g_hStart = nullptr;
static HWND g_hStop = nullptr;
static HWND g_hProgress = nullptr;

static HFONT g_hFontNormal = nullptr;
static HFONT g_hFontBold = nullptr;
static HFONT g_hFontSmall = nullptr;
static HFONT g_hFontMono = nullptr;

static HBRUSH g_hBrushWhite = nullptr;
static HBRUSH g_hBrushBlack = nullptr;
static HBRUSH g_hBrushStart = nullptr;
static HBRUSH g_hBrushStop = nullptr;

static std::vector<HWND> g_tabPages[3];
static const wchar_t* EXTRACTOR_PATH = L"extractor.exe";

static HANDLE g_hProcess = nullptr;
static DWORD g_processId = 0;
static std::atomic<bool> g_isRunning{ false };
static std::atomic<bool> g_stopRequested{ false };

// Helpers
static std::wstring GetWinText(HWND hWnd) {
    int len = GetWindowTextLengthW(hWnd);
    if (len <= 0) return L"";
    std::wstring buf(len + 1, L'\0');
    GetWindowTextW(hWnd, &buf[0], len + 1);
    buf.resize(len);
    return buf;
}

static std::wstring Trim(const std::wstring& s) {
    size_t start = s.find_first_not_of(L" \t\r\n");
    if (start == std::wstring::npos) return L"";
    size_t end = s.find_last_not_of(L" \t\r\n");
    return s.substr(start, end - start + 1);
}

static bool FileExistsW(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
}

static bool IsChecked(int id) {
    return SendMessageW(GetDlgItem(g_hMain, id), BM_GETCHECK, 0, 0) == BST_CHECKED;
}

static std::wstring Utf8ToWide(const std::string& str) {
    if (str.empty()) return L"";
    int size = MultiByteToWideChar(CP_UTF8, 0, str.data(), (int)str.size(), nullptr, 0);
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, str.data(), (int)str.size(), &result[0], size);
    return result;
}

static void PostLog(const std::wstring& msg) {
    if (!g_hMain) return;
    auto* copy = new std::wstring(msg);
    PostMessageW(g_hMain, WM_APPEND_LOG, 0, reinterpret_cast<LPARAM>(copy));
}

static void AppendLogUI(const std::wstring& msg) {
    HWND hLog = GetDlgItem(g_hMain, IDC_TXT_LOG);
    if (!hLog) return;
    std::wstring line = msg + L"\r\n";
    int len = GetWindowTextLengthW(hLog);
    SendMessageW(hLog, EM_SETSEL, len, len);
    SendMessageW(hLog, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(line.c_str()));
    SendMessageW(hLog, EM_SCROLLCARET, 0, 0);
}

static HWND AddCtrl(int tabIdx, const wchar_t* cls, const wchar_t* text, DWORD style,
                    int x, int y, int w, int h, int id, HFONT font = nullptr, DWORD exStyle = 0) {
    HWND hCtrl = CreateWindowExW(exStyle, cls, text, style | WS_CHILD | WS_VISIBLE,
                                 x, y, w, h, g_hMain, (HMENU)(INT_PTR)id, g_hInst, nullptr);
    SendMessageW(hCtrl, WM_SETFONT, (WPARAM)(font ? font : g_hFontNormal), TRUE);
    if (tabIdx >= 0 && tabIdx < 3) {
        g_tabPages[tabIdx].push_back(hCtrl);
    }
    return hCtrl;
}

static void SwitchTab(int idx) {
    for (int i = 0; i < 3; ++i) {
        int show = (i == idx) ? SW_SHOW : SW_HIDE;
        for (HWND h : g_tabPages[i]) {
            ShowWindow(h, show);
        }
    }
    InvalidateRect(g_hMain, nullptr, TRUE);
}

static std::wstring BrowseFile(const wchar_t* filter) {
    wchar_t fileBuf[MAX_PATH] = {};
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hMain;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (GetOpenFileNameW(&ofn)) return fileBuf;
    return L"";
}

static std::wstring BrowseFolder() {
    wchar_t pathBuf[MAX_PATH] = {};
    BROWSEINFOW bi = {};
    bi.hwndOwner = g_hMain;
    bi.lpszTitle = L"Select Destination Folder";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        SHGetPathFromIDListW(pidl, pathBuf);
        CoTaskMemFree(pidl);
        return pathBuf;
    }
    return L"";
}

static std::wstring BuildArguments() {
    std::wstring path = GetWinText(GetDlgItem(g_hMain, IDC_TXT_PATH));
    std::wstring args = L"\"" + path + L"\"";

    std::wstring dest = GetWinText(GetDlgItem(g_hMain, IDC_TXT_DEST));
    if (!Trim(dest).empty() && dest != L"./extracted") {
        args += L" -d \"" + dest + L"\"";
    }

    // Modes
    if (IsChecked(IDC_RB_LIST)) args += L" --list";
    else if (IsChecked(IDC_RB_LIST_ALL)) args += L" --list-all";
    else if (IsChecked(IDC_RB_LIST_ENTRIES)) args += L" --list-entries";
    else if (IsChecked(IDC_RB_TREE)) args += L" --tree";

    // Basic flags
    if (IsChecked(IDC_CHK_ALL)) args += L" -a";
    if (IsChecked(IDC_CHK_SEPARATE)) args += L" -S";
    if (IsChecked(IDC_CHK_SKIP)) args += L" -s";
    if (IsChecked(IDC_CHK_QUIET)) args += L" -q";
    if (IsChecked(IDC_CHK_DRY_RUN)) args += L" --dry-run";

    // Filtering
    std::wstring filter = Trim(GetWinText(GetDlgItem(g_hMain, IDC_TXT_FILTER)));
    if (!filter.empty()) args += L" -f=\"" + filter + L"\"";

    std::wstring partial = Trim(GetWinText(GetDlgItem(g_hMain, IDC_TXT_PARTIAL)));
    if (!partial.empty()) args += L" -p=\"" + partial + L"\"";

    std::wstring pathsFile = GetWinText(GetDlgItem(g_hMain, IDC_TXT_PATHS_FILE));
    if (!Trim(pathsFile).empty() && FileExistsW(pathsFile)) {
        args += L" -P \"" + pathsFile + L"\"";
    }

    // HashFS
    if (IsChecked(IDC_CHK_DEEP)) args += L" -D";
    if (IsChecked(IDC_CHK_RAW)) args += L" --raw";
    if (IsChecked(IDC_CHK_TABLE_AT_END)) args += L" --table-at-end";

    std::wstring salt = Trim(GetWinText(GetDlgItem(g_hMain, IDC_TXT_SALT)));
    if (!salt.empty()) args += L" --salt=" + salt;

    std::wstring addFile = GetWinText(GetDlgItem(g_hMain, IDC_TXT_ADDITIONAL_FILE));
    if (!Trim(addFile).empty() && FileExistsW(addFile)) {
        args += L" --additional \"" + addFile + L"\"";
    }

    // Manual flags
    std::wstring manual = Trim(GetWinText(GetDlgItem(g_hMain, IDC_TXT_MANUAL)));
    if (!manual.empty()) args += L" " + manual;

    return args;
}

static void KillProcessTree() {
    if (!g_hProcess) return;
    g_stopRequested = true;

    DWORD exitCode = 0;
    if (GetExitCodeProcess(g_hProcess, &exitCode) && exitCode == STILL_ACTIVE) {
        TerminateProcess(g_hProcess, 1);
        if (WaitForSingleObject(g_hProcess, 3000) == WAIT_TIMEOUT && g_processId != 0) {
            std::wstring cmd = L"taskkill /F /T /PID " + std::to_wstring(g_processId);
            STARTUPINFOW si = { sizeof(si) };
            si.dwFlags = STARTF_USESHOWWINDOW;
            si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi = {};
            if (CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                WaitForSingleObject(pi.hProcess, INFINITE);
                CloseHandle(pi.hProcess);
                CloseHandle(pi.hThread);
            }
        }
        PostLog(L"\r\n[!] PROCESS TERMINATED.");
    }
}

static void PipeReaderThread(HANDLE hPipe, bool isError) {
    char buffer[4096];
    std::string pending;
    DWORD bytesRead = 0;

    while (ReadFile(hPipe, buffer, sizeof(buffer), &bytesRead, nullptr) && bytesRead > 0) {
        pending.append(buffer, bytesRead);
        size_t pos;
        while ((pos = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            pending.erase(0, pos + 1);
            std::wstring wline = Utf8ToWide(line);
            PostLog(isError ? (L"ERR: " + wline) : wline);
        }
    }
    if (!pending.empty()) {
        std::wstring wline = Utf8ToWide(pending);
        PostLog(isError ? (L"ERR: " + wline) : wline);
    }
    CloseHandle(hPipe);
}

static void RunExtractor() {
    std::wstring path = GetWinText(GetDlgItem(g_hMain, IDC_TXT_PATH));
    if (Trim(path).empty()) {
        MessageBoxW(g_hMain, L"Please select an input file.", L"Input missing", MB_OK | MB_ICONWARNING);
        return;
    }
    if (!FileExistsW(EXTRACTOR_PATH)) {
        MessageBoxW(g_hMain, L"extractor.exe not found!", L"Error", MB_OK | MB_ICONERROR);
        return;
    }

    EnableWindow(g_hStart, FALSE);
    EnableWindow(g_hStop, TRUE);
    ShowWindow(g_hProgress, SW_SHOW);
    SendMessageW(g_hProgress, PBM_SETMARQUEE, TRUE, 30);
    SetWindowTextW(GetDlgItem(g_hMain, IDC_TXT_LOG), L"");

    std::wstring args = BuildArguments();
    AppendLogUI(L">> CMD: " + std::wstring(EXTRACTOR_PATH) + L" " + args + L"\r\n");

    g_isRunning = true;
    g_stopRequested = false;

    std::thread([args]() {
        SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
        HANDLE hOutRead = nullptr, hOutWrite = nullptr;
        HANDLE hErrRead = nullptr, hErrWrite = nullptr;

        if (!CreatePipe(&hOutRead, &hOutWrite, &sa, 0) ||
            !CreatePipe(&hErrRead, &hErrWrite, &sa, 0)) {
            PostLog(L"CRITICAL ERROR: Failed to create pipes.");
            PostMessageW(g_hMain, WM_PROCESS_DONE, 0, 0);
            return;
        }
        SetHandleInformation(hOutRead, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(hErrRead, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW si = { sizeof(si) };
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.hStdOutput = hOutWrite;
        si.hStdError = hErrWrite;
        si.wShowWindow = SW_HIDE;

        std::wstring cmdLine = L"\"" + std::wstring(EXTRACTOR_PATH) + L"\" " + args;
        PROCESS_INFORMATION pi = {};

        if (!CreateProcessW(nullptr, &cmdLine[0], nullptr, nullptr, TRUE,
                            CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(hOutRead);
            CloseHandle(hOutWrite);
            CloseHandle(hErrRead);
            CloseHandle(hErrWrite);
            PostLog(L"CRITICAL ERROR: Failed to start extractor.exe (code " + std::to_wstring(GetLastError()) + L")");
            PostMessageW(g_hMain, WM_PROCESS_DONE, 0, 0);
            return;
        }

        CloseHandle(hOutWrite);
        CloseHandle(hErrWrite);

        g_hProcess = pi.hProcess;
        g_processId = pi.dwProcessId;

        std::thread outThread(PipeReaderThread, hOutRead, false);
        std::thread errThread(PipeReaderThread, hErrRead, true);

        WaitForSingleObject(pi.hProcess, INFINITE);

        DWORD exitCode = 0;
        GetExitCodeProcess(pi.hProcess, &exitCode);

        outThread.join();
        errThread.join();

        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        g_hProcess = nullptr;
        g_processId = 0;

        if (exitCode != 0 && !g_stopRequested) {
            PostLog(L"\r\n>> Process exited with code: " + std::to_wstring(exitCode));
        }

        PostMessageW(g_hMain, WM_PROCESS_DONE, 0, 0);
    }).detach();
}

static void CreateControls() {
    g_hFontNormal = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_hFontBold   = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_hFontSmall  = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_hFontMono   = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");

    g_hBrushWhite = CreateSolidBrush(RGB(255, 255, 255));
    g_hBrushBlack = CreateSolidBrush(RGB(0, 0, 0));
    g_hBrushStart = CreateSolidBrush(RGB(40, 167, 69));
    g_hBrushStop  = CreateSolidBrush(RGB(220, 53, 69));

    // Tab Control
    g_hTab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                             15, 10, 705, 560, g_hMain, (HMENU)IDC_TAB, g_hInst, nullptr);
    SendMessageW(g_hTab, WM_SETFONT, (WPARAM)g_hFontNormal, TRUE);

    TCITEMW tie = {};
    tie.mask = TCIF_TEXT;
    tie.pszText = (LPWSTR)L"Basic";    TabCtrl_InsertItem(g_hTab, 0, &tie);
    tie.pszText = (LPWSTR)L"Advanced"; TabCtrl_InsertItem(g_hTab, 1, &tie);
    tie.pszText = (LPWSTR)L"HashFS";   TabCtrl_InsertItem(g_hTab, 2, &tie);

    const int ox = 30, oy = 42, width = 665;
    int y = oy;

    // --- Tab 0: Basic ---
    AddCtrl(0, L"STATIC", L"INPUT & OUTPUT", SS_LEFT, ox, y, 200, 18, 0, g_hFontBold);
    y += 22;
    AddCtrl(0, L"STATIC", L"Target File/Folder (drag & drop):", SS_LEFT, ox, y, 300, 18, 0);
    y += 20;
    AddCtrl(0, L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, ox, y, 540, 26, IDC_TXT_PATH);
    AddCtrl(0, L"BUTTON", L"Browse...", BS_PUSHBUTTON, ox + 550, y - 1, 100, 28, IDC_BTN_BROWSE);

    y += 38;
    AddCtrl(0, L"STATIC", L"Destination (-d):", SS_LEFT, ox, y, 200, 18, 0);
    y += 20;
    AddCtrl(0, L"EDIT", L"./extracted", ES_AUTOHSCROLL | WS_BORDER, ox, y, 540, 26, IDC_TXT_DEST);
    AddCtrl(0, L"BUTTON", L"Browse...", BS_PUSHBUTTON, ox + 550, y - 1, 100, 28, IDC_BTN_DEST_BROWSE);

    y += 45;
    AddCtrl(0, L"STATIC", L"MODES", SS_LEFT, ox, y, 200, 18, 0, g_hFontBold);
    y += 22;
    HWND rbNormal = AddCtrl(0, L"BUTTON", L"Normal", BS_AUTORADIOBUTTON | WS_GROUP, ox, y, 90, 22, IDC_RB_NORMAL);
    SendMessageW(rbNormal, BM_SETCHECK, BST_CHECKED, 0);
    AddCtrl(0, L"BUTTON", L"List", BS_AUTORADIOBUTTON, ox + 100, y, 70, 22, IDC_RB_LIST);
    AddCtrl(0, L"BUTTON", L"List All", BS_AUTORADIOBUTTON, ox + 180, y, 90, 22, IDC_RB_LIST_ALL);
    AddCtrl(0, L"BUTTON", L"List Entries", BS_AUTORADIOBUTTON, ox + 280, y, 110, 22, IDC_RB_LIST_ENTRIES);
    AddCtrl(0, L"BUTTON", L"Tree", BS_AUTORADIOBUTTON, ox + 400, y, 80, 22, IDC_RB_TREE);

    y += 38;
    AddCtrl(0, L"STATIC", L"FILTERING", SS_LEFT, ox, y, 200, 18, 0, g_hFontBold);
    y += 22;
    AddCtrl(0, L"STATIC", L"Filter Patterns (-f):", SS_LEFT, ox, y, 200, 18, 0);
    AddCtrl(0, L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, ox, y + 20, width, 26, IDC_TXT_FILTER);
    AddCtrl(0, L"STATIC", L"Examples: *volvo*,*scania* | r/\\.pmg$/", SS_LEFT, ox + 5, y + 48, 400, 16, 0, g_hFontSmall);

    y += 74;
    AddCtrl(0, L"STATIC", L"Partial Paths (-p):", SS_LEFT, ox, y, 200, 18, 0);
    AddCtrl(0, L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, ox, y + 20, width, 26, IDC_TXT_PARTIAL);
    AddCtrl(0, L"STATIC", L"Examples: /def,/map | /locale", SS_LEFT, ox + 5, y + 48, 400, 16, 0, g_hFontSmall);

    y += 74;
    AddCtrl(0, L"STATIC", L"Paths File (-P):", SS_LEFT, ox, y, 200, 18, 0);
    AddCtrl(0, L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, ox, y + 20, 540, 26, IDC_TXT_PATHS_FILE);
    AddCtrl(0, L"BUTTON", L"Browse...", BS_PUSHBUTTON, ox + 550, y + 19, 100, 28, IDC_BTN_PATHS_BROWSE);

    y += 60;
    AddCtrl(0, L"BUTTON", L"Extract All (-a)", BS_AUTOCHECKBOX, ox, y, 140, 22, IDC_CHK_ALL);
    AddCtrl(0, L"BUTTON", L"Separate Folders (-S)", BS_AUTOCHECKBOX, ox + 150, y, 190, 22, IDC_CHK_SEPARATE);
    AddCtrl(0, L"BUTTON", L"Skip Existing (-s)", BS_AUTOCHECKBOX, ox + 350, y, 160, 22, IDC_CHK_SKIP);

    y += 28;
    AddCtrl(0, L"BUTTON", L"Quiet (-q)", BS_AUTOCHECKBOX, ox, y, 140, 22, IDC_CHK_QUIET);
    AddCtrl(0, L"BUTTON", L"Dry Run (--dry-run)", BS_AUTOCHECKBOX, ox + 150, y, 180, 22, IDC_CHK_DRY_RUN);

    // --- Tab 1: Advanced ---
    y = oy;
    AddCtrl(1, L"STATIC", L"MANUAL FLAGS", SS_LEFT, ox, y, 200, 18, 0, g_hFontBold);
    y += 25;
    AddCtrl(1, L"STATIC", L"Additional command-line flags (advanced):", SS_LEFT, ox, y, 350, 18, 0);
    AddCtrl(1, L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, ox, y + 20, width, 26, IDC_TXT_MANUAL);

    y += 70;
    AddCtrl(1, L"STATIC", L"LOG OUTPUT", SS_LEFT, ox, y, 200, 18, 0, g_hFontBold);
    y += 25;
    AddCtrl(1, L"EDIT", L"", ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL | WS_BORDER,
            ox, y, width, 340, IDC_TXT_LOG, g_hFontMono);

    // --- Tab 2: HashFS ---
    y = oy;
    AddCtrl(2, L"STATIC", L"HashFS OPTIONS", SS_LEFT, ox, y, 200, 18, 0, g_hFontBold);
    y += 25;
    AddCtrl(2, L"BUTTON", L"Deep Mode (--deep)", BS_AUTOCHECKBOX, ox, y, 180, 22, IDC_CHK_DEEP);
    AddCtrl(2, L"BUTTON", L"Raw Dumps (--raw)", BS_AUTOCHECKBOX, ox + 200, y, 180, 22, IDC_CHK_RAW);
    AddCtrl(2, L"BUTTON", L"Table at End (--table-at-end)", BS_AUTOCHECKBOX, ox + 400, y, 230, 22, IDC_CHK_TABLE_AT_END);

    y += 40;
    AddCtrl(2, L"STATIC", L"Override Salt (--salt):", SS_LEFT, ox, y, 200, 18, 0);
    AddCtrl(2, L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, ox, y + 20, 300, 26, IDC_TXT_SALT);

    y += 65;
    AddCtrl(2, L"STATIC", L"Additional Paths File (--additional):", SS_LEFT, ox, y, 300, 18, 0);
    AddCtrl(2, L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, ox, y + 20, 540, 26, IDC_TXT_ADDITIONAL_FILE);
    AddCtrl(2, L"BUTTON", L"Browse...", BS_PUSHBUTTON, ox + 550, y + 19, 100, 28, IDC_BTN_ADDITIONAL_BROWSE);

    // Progress bar & Start/Stop buttons
    g_hProgress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr, WS_CHILD | PBS_MARQUEE,
                                  15, 576, 705, 8, g_hMain, (HMENU)IDC_PROGRESS, g_hInst, nullptr);

    g_hStart = CreateWindowExW(0, L"BUTTON", L"START EXTRACTION", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                               15, 592, 345, 45, g_hMain, (HMENU)IDC_BTN_START, g_hInst, nullptr);
    g_hStop  = CreateWindowExW(0, L"BUTTON", L"STOP", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_DISABLED,
                               375, 592, 345, 45, g_hMain, (HMENU)IDC_BTN_STOP, g_hInst, nullptr);

    SwitchTab(0);
}

static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        g_hMain = hWnd;
        CreateControls();
        DragAcceptFiles(hWnd, TRUE);
        if (!FileExistsW(EXTRACTOR_PATH)) {
            MessageBoxW(hWnd, L"extractor.exe not found!\nPlease place it in this folder.",
                        L"Warning", MB_OK | MB_ICONWARNING);
        }
        return 0;

    case WM_DROPFILES: {
        HDROP hDrop = (HDROP)wParam;
        wchar_t filePath[MAX_PATH] = {};
        if (DragQueryFileW(hDrop, 0, filePath, MAX_PATH)) {
            SetWindowTextW(GetDlgItem(hWnd, IDC_TXT_PATH), filePath);
        }
        DragFinish(hDrop);
        return 0;
    }

    case WM_NOTIFY: {
        LPNMHDR nm = (LPNMHDR)lParam;
        if (nm->idFrom == IDC_TAB && nm->code == TCN_SELCHANGE) {
            SwitchTab(TabCtrl_GetCurSel(g_hTab));
        }
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wParam);
        switch (id) {
        case IDC_BTN_BROWSE: {
            auto f = BrowseFile(L"SCS files (*.scs)\0*.scs\0All files (*.*)\0*.*\0");
            if (!f.empty()) SetWindowTextW(GetDlgItem(hWnd, IDC_TXT_PATH), f.c_str());
            break;
        }
        case IDC_BTN_DEST_BROWSE: {
            auto d = BrowseFolder();
            if (!d.empty()) SetWindowTextW(GetDlgItem(hWnd, IDC_TXT_DEST), d.c_str());
            break;
        }
        case IDC_BTN_PATHS_BROWSE: {
            auto f = BrowseFile(L"All files (*.*)\0*.*\0");
            if (!f.empty()) SetWindowTextW(GetDlgItem(hWnd, IDC_TXT_PATHS_FILE), f.c_str());
            break;
        }
        case IDC_BTN_ADDITIONAL_BROWSE: {
            auto f = BrowseFile(L"All files (*.*)\0*.*\0");
            if (!f.empty()) SetWindowTextW(GetDlgItem(hWnd, IDC_TXT_ADDITIONAL_FILE), f.c_str());
            break;
        }
        case IDC_BTN_START:
            RunExtractor();
            break;
        case IDC_BTN_STOP:
            KillProcessTree();
            break;
        }
        return 0;
    }

    case WM_DRAWITEM: {
        LPDRAWITEMSTRUCT dis = (LPDRAWITEMSTRUCT)lParam;
        if (dis->CtlID == IDC_BTN_START || dis->CtlID == IDC_BTN_STOP) {
            bool disabled = (dis->itemState & ODS_DISABLED) != 0;
            HBRUSH br = disabled ? GetSysColorBrush(COLOR_BTNFACE)
                                 : (dis->CtlID == IDC_BTN_START ? g_hBrushStart : g_hBrushStop);
            FillRect(dis->hDC, &dis->rcItem, br);
            SetBkMode(dis->hDC, TRANSPARENT);
            SetTextColor(dis->hDC, disabled ? GetSysColor(COLOR_GRAYTEXT) : RGB(255, 255, 255));
            SelectObject(dis->hDC, g_hFontBold);
            const wchar_t* label = (dis->CtlID == IDC_BTN_START) ? L"START EXTRACTION" : L"STOP";
            DrawTextW(dis->hDC, label, -1, &dis->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            return TRUE;
        }
        break;
    }

    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wParam;
        HWND hCtrl = (HWND)lParam;
        if (hCtrl == GetDlgItem(hWnd, IDC_TXT_LOG)) {
            SetTextColor(hdc, RGB(144, 238, 144)); // LightGreen
            SetBkColor(hdc, RGB(0, 0, 0));
            return (LRESULT)g_hBrushBlack;
        }
        SetBkColor(hdc, RGB(255, 255, 255));
        return (LRESULT)g_hBrushWhite;
    }

    case WM_APPEND_LOG: {
        auto* msgPtr = reinterpret_cast<std::wstring*>(lParam);
        if (msgPtr) {
            AppendLogUI(*msgPtr);
            delete msgPtr;
        }
        return 0;
    }

    case WM_PROCESS_DONE:
        g_isRunning = false;
        EnableWindow(g_hStart, TRUE);
        EnableWindow(g_hStop, FALSE);
        SendMessageW(g_hProgress, PBM_SETMARQUEE, FALSE, 0);
        ShowWindow(g_hProgress, SW_HIDE);
        AppendLogUI(L"\r\n>> Operation finished.");
        return 0;

    case WM_CLOSE:
        KillProcessTree();
        DestroyWindow(hWnd);
        return 0;

    case WM_DESTROY:
        DeleteObject(g_hFontNormal);
        DeleteObject(g_hFontBold);
        DeleteObject(g_hFontSmall);
        DeleteObject(g_hFontMono);
        DeleteObject(g_hBrushWhite);
        DeleteObject(g_hBrushBlack);
        DeleteObject(g_hBrushStart);
        DeleteObject(g_hBrushStop);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int nCmdShow) {
    g_hInst = hInstance;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_TAB_CLASSES | ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&icc);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    const wchar_t* CLASS_NAME = L"ScsExtractorGuiWnd";
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = CLASS_NAME;
    RegisterClassExW(&wc);

    RECT rc = { 0, 0, 735, 655 };
    DWORD style = WS_OVERLAPPEDWINDOW;
    AdjustWindowRect(&rc, style, FALSE);

    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    HWND hWnd = CreateWindowExW(0, CLASS_NAME, L"SCS Extractor GUI", style,
                                x, y, w, h, nullptr, nullptr, hInstance, nullptr);
    ShowWindow(hWnd, nCmdShow);
    UpdateWindow(hWnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return 0;
}