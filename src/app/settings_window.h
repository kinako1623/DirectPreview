#pragma once
#include "options.h"
namespace {
// Why the pictures of scenes are read back, or nothing. A separate NestedSceneBoost.aux2 that came first has replaced
// the same functions, so ours are left out.
const wchar_t* scenesOff(){
    if(hooks && scene::working())return nullptr;
    return GetModuleHandleW(L"NestedSceneBoost.aux2")?L"別に導入した NestedSceneBoost.aux2 が動作しています":L"この AviUtl2 では使えません";
}
void enableChecks(HWND w){
    eachSetting([&](auto& s){ // a parent comes before what depends on it
        EnableWindow(GetDlgItem(w,s.id),usable(s) && (!s.parent || (IsDlgButtonChecked(w,s.parent) && IsWindowEnabled(GetDlgItem(w,s.parent)))));
    });
    EnableWindow(GetDlgItem(w,IDC_NESTED),!scenesOff());
    EnableWindow(GetDlgItem(w,IDC_LIMIT_MB),!scenesOff() && IsDlgButtonChecked(w,IDC_NESTED));
    EnableWindow(GetDlgItem(w,IDC_ROOM_MB),usable(*setting(IDC_ROOM)) && IsDlgButtonChecked(w,IDC_ROOM));
}
void showResult(HWND w){
    Result r;
    {std::lock_guard lock(turning);r=previous;}
    const auto& c=r.shown.stats;
    wchar_t text[640]=L"まだ再生していません";
    if(c.requests)swprintf_s(text,L"再生速度 %.2f fps　先読みサイズ %u × %u\nDirect3D 11 で表示 %llu / %llu 枚　表示失敗 %llu 枚　CPU への読み戻し %llu 枚\n"
        L"図形　GPU %u 回　Direct2D %u 回\n文字　GPU %u 回　うち一部を Direct2D %u 回",
        c.fps(),c.storedW,c.storedH,c.presented,c.displayed,c.missed,c.requests-c.sent+c.mapped,
        r.drawn.shaderDraws,r.drawn.draws,r.drawn.texts,r.drawn.mixedTexts);
    SetDlgItemTextW(w,IDC_RESULT,text);
    if(const auto why=scenesOff())SetDlgItemTextW(w,IDC_NESTED_NOTE,why);
}
void describe(HWND w,int id){
    const auto s=setting(id);
    if(!s || GetWindowLongPtrW(w,DWLP_USER)==id)return; // the mouse moves a lot
    SetWindowLongPtrW(w,DWLP_USER,id);
    const wchar_t* hint{};
    const auto length=LoadStringW(reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(w,GWLP_HINSTANCE)),id,reinterpret_cast<wchar_t*>(&hint),0);
    std::wstring text(hint,length);
    if(!usable(*s))text=(hooks?L"本体の処理が予測と異なっているか、別のプラグインが変更しています\n"
                              :L"この AviUtl2 のバージョンでは使えません\n")+text;
    SetDlgItemTextW(w,IDC_HINT,text.c_str());
}
bool guessAgain=false; // after the next start, although it went wrong before
// Returns the VRAM limit that is not a number the user could mean, or 0.
int applyChecks(HWND w){
    std::optional<unsigned> limit,room; // none for the automatic one
    const auto read=[&](int id,std::optional<unsigned>& to){
        if(!GetWindowTextLengthW(GetDlgItem(w,id)))return true;
        BOOL valid{};
        to=GetDlgItemInt(w,id,&valid,FALSE);
        return valid && *to;
    };
    if(!IsDlgButtonChecked(w,IDC_NESTED))limit=0;
    else if(!read(IDC_LIMIT_MB,limit))return IDC_LIMIT_MB;
    if(!read(IDC_ROOM_MB,room) && IsDlgButtonChecked(w,IDC_ROOM))return IDC_ROOM_MB;
    {
        std::lock_guard lock(turning);
        eachSetting([&](auto& s){s.chosen=IsDlgButtonChecked(w,s.id)!=0;});
        applyOptions();
    }
    if(guessAgain)for(const auto key:{gaveUp,refusals,suspects})setNote(key,nullptr);
    bool saved=saveSettings();
    if(!scenesOff())saved=scene::saveCacheLimit(limit) && saved;
    saved=buffers::saveRoomLimit(room.value_or(0)) && saved;
    if(!saved)MessageBoxW(w,L"設定を保存できませんでした。プラグインのフォルダーに書き込めるか確認してください。\n変更は今回の起動中のみ有効です",
                          L"DirectPreview",MB_OK|MB_ICONWARNING);
    return 0;
}
INT_PTR CALLBACK settingsDialog(HWND w,UINT message,WPARAM wp,LPARAM){
    if(message==WM_INITDIALOG){
        guessAgain=false;
        eachSetting([&](auto& s){CheckDlgButton(w,s.id,s.chosen);});
        const auto limit=scene::cacheLimit();
        CheckDlgButton(w,IDC_NESTED,!limit || *limit);
        for(const int id:{IDC_LIMIT_MB,IDC_ROOM_MB})SendDlgItemMessageW(w,id,EM_SETLIMITTEXT,7,0);
        if(limit && *limit)SetDlgItemInt(w,IDC_LIMIT_MB,UINT(*limit>>20),FALSE);
        if(const auto room=buffers::roomLimit())SetDlgItemInt(w,IDC_ROOM_MB,UINT(room>>20),FALSE);
        enableChecks(w);
        showResult(w);
        SetDlgItemTextW(w,IDC_HINT,hooks?L"マウスを重ねると説明を表示"
                                        :L"この AviUtl2 のバージョンでは使えません");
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
    else if(id==IDC_NESTED || setting(id))enableChecks(w);
    else if(id==IDC_ALL_ON || id==IDC_ALL_OFF || id==IDC_DEFAULTS){
        eachSetting([&](auto& s){if(id==IDC_DEFAULTS)CheckDlgButton(w,s.id,s.usual);else if(s.id>=IDC_VERTICES && s.id<=IDC_TAGS)CheckDlgButton(w,s.id,id==IDC_ALL_ON);});
        if(id!=IDC_DEFAULTS)CheckDlgButton(w,IDC_NESTED,id==IDC_ALL_ON); // the buttons are for all that stands below them
        else{
            CheckDlgButton(w,IDC_NESTED,TRUE);
            for(const int limit:{IDC_LIMIT_MB,IDC_ROOM_MB})SetDlgItemTextW(w,limit,L"");
            guessAgain=true;
        }
        enableChecks(w);
    }
    else if(const int wrong=id==IDOK?applyChecks(w):0){
        MessageBoxW(w,L"VRAM の上限には 1 以上の整数を入力してください",L"DirectPreview",MB_OK|MB_ICONWARNING);
        SetFocus(GetDlgItem(w,wrong));
    }
    else if(id==IDOK || id==IDCANCEL)EndDialog(w,id);
    return TRUE;
}
void openSettings(HWND w,HINSTANCE module){
    if(editor && editor->get_edit_state()!=EDIT_HANDLE::EDIT_STATE_EDIT)
        MessageBoxW(w,L"再生または出力を止めてから開いてください",L"DirectPreview",MB_OK);
    else DialogBoxW(module,MAKEINTRESOURCEW(IDD_SETTINGS),w,settingsDialog);
}
}
