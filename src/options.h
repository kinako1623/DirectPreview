#pragma once
#include "hooks/install.h"
#include "settings.h"
namespace {
fs::path settings;
// Everything the settings window can switch, in its order.
struct Option {
    int id;
    const wchar_t* key;
    bool initial;
    std::array<std::atomic<bool>*,2> flags;
    bool(*found)(); // the host has the code as we know it and nobody else changed it
    int parent;     // works only together with this one
    const wchar_t* hint;
    bool chosen=initial;
};
Option options[]{
    {IDC_DIRECT,L"Direct3D",true,{&direct},[]{return readOriginal && displayOriginal;},0,
        L"描画した映像を CPU に読み戻さず GPU から直接表示。オフにすると AviUtl2 標準の表示に戻り、下の 4 項目も無効になる"},
    {IDC_FIGURES,L"Figures",true,{&gpuFigures},[]{return drawOriginal!=nullptr;},IDC_DIRECT,
        L"円や多角形などを Direct2D ではなくコンピュートシェーダーで描画。プレビュー時のGPU負荷が上昇し、標準描画とは輪郭の滑らかさが若干異なるが、編集画面・書き出しは標準のまま"},
    {IDC_STROKES,L"Strokes",true,{&gpuStrokes},[]{return drawOriginal!=nullptr;},IDC_FIGURES,
        L"ライン幅を指定した図形もコンピュートシェーダーで描画"},
    {IDC_TEXTS,L"Texts",true,{&gpuTexts},[]{return textOriginal!=nullptr;},IDC_DIRECT,
        L"文字を Direct2D ではなく GPU シェーダーで描画。プレビュー時のGPU負荷が上昇し、標準描画とは輪郭の滑らかさが若干異なるが、編集画面・書き出しは標準のまま"},
    {IDC_PACE,L"Pace",true,{&pace},[]{return true;},IDC_DIRECT,
        L"GPU 処理が追いつかないプロジェクトで描画が先行しすぎて表示が止まるのを防止"},
    {IDC_AHEAD,L"ReadAhead",true,{&readAhead},[]{return preloadOriginal!=nullptr;},0,
        L"動画フレームの読み込み待機を削減。同時表示中の動画 3 フレーム分が ImageCacheSize を超える場合は動作しない"},
    {IDC_BLOCKS,L"ReuseMemory",true,{&reuseBlocks},[]{return allocOriginal!=nullptr;},0,
        L"1 MiB 以上のメモリを OS に返さず再利用する。再生中のメモリ使用量が最大 128 MiB 増加"},
    {IDC_VIEWS,L"ReuseViews",true,{&keepViews},[]{return viewsReady;},0,
        L"描画用テクスチャのビューを再生成せず使い回す。再生停止時に解放"},
    {IDC_YIELD,L"YieldWait",true,{&yieldWait},[]{return updateOriginal!=nullptr;},0,
        L"次フレームの表示時刻に合わせて画面を更新。待機中も描画スレッドが完成したフレームを受け渡せるようになり、CPU 負荷を下げる。音声を最大約 2 秒分先に渡し、途切れ防止"},
    {IDC_VERTICES,L"Vertices",true,{&freshVertices},[]{return positionsOriginal!=nullptr;},0,
        L"四角形の描画ごとの GPU 処理待機を省略。オブジェクト数や分割数が多いプロジェクトで効果的"},
    {IDC_ROOM,L"TextureCache",true,{&keepRoom},[]{return createOriginal!=nullptr;},0,
        L"上限不足でテクスチャの再生成が発生しているときのみ、OS が割り当てる VRAM の半分まで再生・書き出し中の上限を拡張"},
    {IDC_SCRIPTS,L"Scripts",true,{&scriptsJit::on,&scriptsLua::on},[]{return scriptsReady;},0,
        L"設定値のみが異なるスクリプトの再解析を省略し、解析済みの関数に値を渡して実行"},
    {IDC_SOURCES,L"ShaderSources",true,{&tradeSources},[]{return scriptShaderOriginal!=nullptr;},0,
        L"全画素を書き換えるシェーダーにおいて、obj.pixelshader で同一画像を参照しつつ上書きする際、画像全体のコピーを省略"},
    {IDC_PARTS,L"BlendParts",true,{&copyParts},[]{return objectOriginal!=nullptr;},0,
        L"「通常」以外の合成モードで画面全体ではなくオブジェクトが描画される範囲のみをコピー"},
    {IDC_SHARES,L"SharePictures",true,{&shareStills},[]{return cloneOriginal && sameSize;},0,
        L"画像ファイルとシーンの映像を毎フレームコピーせずエフェクトやスクリプトが書き込む直前までコピーを遅延させる"},
    {IDC_LEND,L"ShareParts",true,{&lendCopies},[]{return makeOriginal!=nullptr;},IDC_SHARES,
        L"個別オブジェクトの分割時に同じ画像を個数分コピーしないようにする。仮想バッファへの合成時のコピーも抑制"},
    {IDC_READS,L"MovieReads",true,{&tradeReads},[]{return convertOriginal!=nullptr;},0,
        L"入力プラグインから渡されたYUY2・64 ビット形式の画像をコピーせずに受け取る"},
    {IDC_STILLS,L"CountStills",true,{&countOnce},[]{return stillOriginal!=nullptr;},0,
        L"同じ画像を複数箇所で使用しても 1 枚としてカウントし、VramCacheSize の上限超過による GPU への再転送を防止"},
    {IDC_MODELS,L"Models",true,{&keepModels},[]{return outputOriginal && modelsRight;},0,
        L"モデルファイルの頂点データを毎フレーム作り直さずに使い回す。三角形 10 万個のモデルで最大約 32 MiB のメモリを使用"},
    {IDC_TAGS,L"Tags",true,{&ownTags,&sharedPatterns},[]{return regexOriginal || searchOriginal;},0,
        L"制御文字を検出する正規表現をテキストごとに毎フレーム構築しないようにする"},
};
Option* option(int id){
    const auto found=std::find_if(std::begin(options),std::end(options),[&](auto& o){return o.id==id;});
    return found==std::end(options)?nullptr:found;
}
bool usable(const Option& o){return hooks && o.found();}
bool active(const Option& o){return o.chosen && usable(o) && (!o.parent || active(*option(o.parent)));}
void applyOptions(){
    for(const auto& o:options)for(auto flag:o.flags)if(flag)*flag=active(o);
    setWait(yieldWait);
}
// Functions that are only similar may not do what we think. While they are in use, the settings file names this pair of
// host and plugin. If the last run left it there, it did not end properly, and the same pair does not guess again.
// Another AviUtl2 that is running already may have written that name, so only the first one keeps it.
constexpr wchar_t guessing[]=L"Guessing",gaveUp[]=L"GuessFailed";
HANDLE firstHere{};
std::wstring pairName(){
    const auto image=reinterpret_cast<const BYTE*>(GetModuleHandleW(nullptr));
    const auto header=reinterpret_cast<const IMAGE_NT_HEADERS*>(image+reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
    wchar_t name[64];
    swprintf_s(name,L"%08lx-%08lx-" PREVIEW_VERSION,header->FileHeader.TimeDateStamp,header->OptionalHeader.SizeOfImage);
    return name;
}
std::wstring note(const wchar_t* key){
    wchar_t text[64]{};
    GetPrivateProfileStringW(L"PreviewDirect",key,L"",text,64,settings.c_str());
    return text;
}
void setNote(const wchar_t* key,const wchar_t* text){WritePrivateProfileStringW(L"PreviewDirect",key,text,settings.c_str());}
void loadSettings(){
    wchar_t file[32768]{};
    HMODULE self{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&loadSettings),&self);
    const auto n=GetModuleFileNameW(self,file,32768);
    if(!n || n>=32768)return;
    settings=fs::path(file).replace_extension(L".ini");
    for(auto& o:options)o.chosen=GetPrivateProfileIntW(L"PreviewDirect",o.key,o.initial,settings.c_str())!=0;
    const auto pair=pairName();
    // Windows closes it with the program, however that ends. The others must not hold on to it.
    firstHere=CreateMutexW(nullptr,FALSE,(L"PreviewDirect-"+std::to_wstring(std::hash<std::wstring>{}(settings.native()))).c_str());
    if(firstHere && GetLastError()==ERROR_ALREADY_EXISTS)CloseHandle(std::exchange(firstHere,nullptr));
    if(firstHere && note(guessing)==pair){
        setNote(gaveUp,pair.c_str());
        nsb::log(L"PreviewDirect: 近い関数を使った前回が正常に終了しなかったため、この AviUtl2 では使いません");
    }
    if(firstHere && !note(guessing).empty())setNote(guessing,nullptr);
    noGuesses=note(gaveUp)==pair;
}
void markGuesses(bool running){
    if(firstHere && !host::Build::functions(avihook::Match::similar).empty())setNote(guessing,running?pairName().c_str():nullptr);
    if(firstHere && !running)CloseHandle(std::exchange(firstHere,nullptr));
}
bool saveSettings(){
    bool saved=!settings.empty();
    for(const auto& o:options)saved=saved && WritePrivateProfileStringW(L"PreviewDirect",o.key,o.chosen?L"1":L"0",settings.c_str());
    return saved;
}
}
