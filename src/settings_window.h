#pragma once
#include "options.h"
namespace nsb { // built in from ../NestedSceneBoost
std::wstring install();
void logFallbacks();
const wchar_t* cacheIniPath();
std::optional<uint64_t> cacheLimitBytes(const wchar_t* ini,bool useEnvironment);
bool saveCacheLimit(std::optional<unsigned> mib);
}
namespace {
// Why the built-in NestedSceneBoost is not running. Empty while it is.
std::wstring nestedOff;
void startNested(){
    // A separate NestedSceneBoost.aux2 replaces the same functions. If it came first, leave them to it.
    if(GetModuleHandleW(L"NestedSceneBoost.aux2")){nestedOff=L"別に導入した NestedSceneBoost.aux2 が動作しています";return;}
    // Its pictures live in the host's cache and are released by code in here, so stay loaded.
    HMODULE pin{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,reinterpret_cast<LPCWSTR>(&startNested),&pin);
    const auto step=nsb::install();
    if(!step.empty())nestedOff=L"この AviUtl2 では使えません 検査に失敗した項目: "+step;
}
void enableChecks(HWND w){
    for(const auto& o:options) // a parent comes before what depends on it
        EnableWindow(GetDlgItem(w,o.id),usable(o) && (!o.parent || (IsDlgButtonChecked(w,o.parent) && IsWindowEnabled(GetDlgItem(w,o.parent)))));
    EnableWindow(GetDlgItem(w,IDC_NESTED),nestedOff.empty());
    EnableWindow(GetDlgItem(w,IDC_LIMIT_MB),nestedOff.empty() && IsDlgButtonChecked(w,IDC_NESTED));
}
void showResult(HWND w){
    Counts c;
    {std::lock_guard lock(gate);c=previous;}
    wchar_t text[640]=L"まだ再生していません";
    if(c.requests)swprintf_s(text,L"再生速度 %.2f fps　先読みサイズ %u × %u\nDirect3D 11 で表示 %llu / %llu 枚　表示失敗 %llu 枚　CPU への読み戻し %llu 枚\n"
        L"図形　GPU %u 回　Direct2D %u 回　画面外で省略 %u 回　部分描画 %u 回\n文字　GPU %u 回　うち一部を Direct2D %u 回",
        c.fps(),c.storedW,c.storedH,c.presented,c.displayed,c.missed,c.requests-c.sent+c.mapped,
        c.shaderDraws,c.draws,c.culled,c.clipped,c.texts,c.mixedTexts);
    SetDlgItemTextW(w,IDC_RESULT,text);
    if(!nestedOff.empty())SetDlgItemTextW(w,IDC_NESTED_NOTE,nestedOff.c_str());
}
void describe(HWND w,int id){
    const auto o=option(id);
    if(!o || GetWindowLongPtrW(w,DWLP_USER)==id)return; // the mouse moves a lot
    SetWindowLongPtrW(w,DWLP_USER,id);
    std::wstring text=o->hint;
    if(!usable(*o))text=(hooks?L"本体の処理が予測と異なっているか、別のプラグインが変更しています\n"
                              :L"この AviUtl2 のバージョンでは使えません\n")+text;
    SetDlgItemTextW(w,IDC_HINT,text.c_str());
}
bool guessAgain=false; // after the next start, although it went wrong before
// False if the VRAM limit is not a number the user could mean.
bool applyChecks(HWND w){
    std::optional<unsigned> limit; // none lets NestedSceneBoost choose
    if(!IsDlgButtonChecked(w,IDC_NESTED))limit=0;
    else if(GetWindowTextLengthW(GetDlgItem(w,IDC_LIMIT_MB))){
        BOOL valid{};
        limit=GetDlgItemInt(w,IDC_LIMIT_MB,&valid,FALSE);
        if(!valid || !*limit)return false;
    }
    {
        std::scoped_lock lock(gate,figureGate);
        for(auto& o:options)o.chosen=IsDlgButtonChecked(w,o.id)!=0;
        applyOptions();
    }
    if(guessAgain)setNote(gaveUp,nullptr);
    bool saved=saveSettings();
    if(nestedOff.empty())saved=nsb::saveCacheLimit(limit) && saved;
    if(!saved)MessageBoxW(w,L"設定を保存できませんでした。プラグインのフォルダーに書き込めるか確認してください。\n変更は今回の起動中のみ有効です",
                          L"PreviewDirect",MB_OK|MB_ICONWARNING);
    return true;
}
INT_PTR CALLBACK settingsDialog(HWND w,UINT message,WPARAM wp,LPARAM){
    if(message==WM_INITDIALOG){
        guessAgain=false;
        for(const auto& o:options)CheckDlgButton(w,o.id,o.chosen);
        const auto limit=nsb::cacheLimitBytes(nsb::cacheIniPath(),false);
        CheckDlgButton(w,IDC_NESTED,!limit || *limit);
        SendDlgItemMessageW(w,IDC_LIMIT_MB,EM_SETLIMITTEXT,7,0);
        if(limit && *limit)SetDlgItemInt(w,IDC_LIMIT_MB,UINT(*limit>>20),FALSE);
        enableChecks(w);
        showResult(w);
        SetDlgItemTextW(w,IDC_HINT,hooks?L"マウスを重ねると説明を表示"
                                        :L"この AviUtl2 のバージョンでは使えません。シーン設定だけが働く場合があります");
        return TRUE;
    }
    if(message==WM_SETCURSOR){ // a disabled control is found this way too
        POINT p{};
        GetCursorPos(&p);ScreenToClient(w,&p);
        if(const auto child=RealChildWindowFromPoint(w,p))describe(w,GetDlgCtrlID(child));
        return FALSE;
    }
    if(message!=WM_COMMAND)return FALSE;
    const int id=LOWORD(wp);
    if(HIWORD(wp)==BN_SETFOCUS)describe(w,id);
    else if(id==IDC_NESTED || option(id))enableChecks(w);
    else if(id==IDC_ALL_ON || id==IDC_ALL_OFF || id==IDC_DEFAULTS){
        for(const auto& o:options)
            if(id==IDC_DEFAULTS)CheckDlgButton(w,o.id,o.initial);
            else if(o.id>=IDC_AHEAD)CheckDlgButton(w,o.id,id==IDC_ALL_ON);
        if(id==IDC_DEFAULTS){
            CheckDlgButton(w,IDC_NESTED,TRUE);
            SetDlgItemTextW(w,IDC_LIMIT_MB,L"");
            guessAgain=true;
        }
        enableChecks(w);
    }
    else if(id==IDOK && !applyChecks(w)){
        MessageBoxW(w,L"VRAM の上限には 1 以上の整数を入力してください",L"PreviewDirect",MB_OK|MB_ICONWARNING);
        SetFocus(GetDlgItem(w,IDC_LIMIT_MB));
    }
    else if(id==IDOK || id==IDCANCEL)EndDialog(w,id);
    return TRUE;
}
void openSettings(HWND w,HINSTANCE module){
    if(editor && editor->get_edit_state()!=EDIT_HANDLE::EDIT_STATE_EDIT)
        MessageBoxW(w,L"再生または出力を止めてから開いてください",L"PreviewDirect",MB_OK);
    else DialogBoxW(module,MAKEINTRESOURCEW(IDD_SETTINGS),w,settingsDialog);
}
}
