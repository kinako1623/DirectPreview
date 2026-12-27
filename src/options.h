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
        L"描いた映像を CPU に読み戻さず、GPU から直接表示します。外すと AviUtl2 の標準の表示に戻り、下の 4 つも働きません。"},
    {IDC_FIGURES,L"Figures",false,{&gpuFigures},[]{return drawOriginal!=nullptr;},IDC_DIRECT,
        L"円や多角形などを Direct2D の代わりに計算シェーダーで描きます。輪郭の滑らかさが標準の描画と少し変わります。編集画面と書き出しは標準の描画のままです。"},
    {IDC_STROKES,L"Strokes",true,{&gpuStrokes},[]{return drawOriginal!=nullptr;},IDC_FIGURES,
        L"ライン幅を指定した図形も計算シェーダーで描きます。輪郭の滑らかさが標準の描画と少し変わります。"},
    {IDC_TEXTS,L"Texts",false,{&gpuTexts},[]{return textOriginal!=nullptr;},IDC_DIRECT,
        L"文字を Direct2D の代わりに GPU のシェーダーで描きます。輪郭の滑らかさが標準の描画と少し変わります。編集画面と書き出しは標準の描画のままです。"},
    {IDC_PACE,L"Pace",true,{&pace},[]{return true;},IDC_DIRECT,
        L"GPU の処理が追いつかない作品で、描画が何フレームも先に進んで表示が止まるのを防ぎます。"},
    {IDC_AHEAD,L"ReadAhead",true,{&readAhead},[]{return preloadOriginal!=nullptr;},0,
        L"動画の読み込みを待つ時間を減らします。同時に映る動画の 3 フレーム分が ImageCacheSize を超える場合は先読みしません。"},
    {IDC_BLOCKS,L"ReuseMemory",true,{&reuseBlocks},[]{return allocOriginal!=nullptr;},0,
        L"1 MiB 以上のメモリーを Windows に返さず、次の確保に使います。再生中のメモリー使用量が最大 128 MiB 増えます。"},
    {IDC_VIEWS,L"ReuseViews",true,{&keepViews},[]{return viewsReady;},0,
        L"テクスチャを描画に使うためのビューを、毎回作り直さずに残します。再生を止めると解放します。"},
    {IDC_YIELD,L"YieldWait",true,{&yieldWait},[]{return updateOriginal!=nullptr;},0,
        L"次の映像の表示時刻を待つ間、描画スレッドが完成した映像を渡せるようにします。CPU の使用量も減ります。"},
    {IDC_VERTICES,L"Vertices",true,{&freshVertices},[]{return positionsOriginal!=nullptr;},0,
        L"四角形を描くたびに GPU の完了を待つのをやめます。オブジェクトや分割の数が多い作品で差が出ます。"},
    {IDC_ROOM,L"TextureCache",true,{&keepRoom},[]{return createOriginal!=nullptr;},0,
        L"上限が足りずにテクスチャを作り直しているときだけ、再生中と書き出し中に上限を広げます。Windows が割り当てる VRAM の半分まで使います。"},
    {IDC_SCRIPTS,L"Scripts",true,{&scriptsJit::on,&scriptsLua::on},[]{return scriptsReady;},0,
        L"設定値だけが違うスクリプトを解析し直さず、解析済みの関数に値を渡して実行します。"},
    {IDC_SOURCES,L"ShaderSources",true,{&tradeSources},[]{return scriptShaderOriginal!=nullptr;},0,
        L"obj.pixelshader が同じ画像を読みながら上書きするとき、画像全体の複製を省きます。全画素を書き換えるシェーダーだけが対象です。"},
    {IDC_PARTS,L"BlendParts",true,{&copyParts},[]{return objectOriginal!=nullptr;},0,
        L"「通常」以外の合成モードで、画面全体ではなくオブジェクトが載る範囲だけを複製します。"},
    {IDC_SHARES,L"SharePictures",true,{&shareStills},[]{return cloneOriginal && sameSize;},0,
        L"画像ファイルを毎フレーム複製せず、効果やスクリプトが書き込む直前に複製します。"},
    {IDC_LEND,L"ShareParts",true,{&lendCopies},[]{return makeOriginal!=nullptr;},IDC_SHARES,
        L"個別オブジェクトへの分割で、同じ画像を個数分だけ複製するのをやめます。スクリプトの仮想バッファへの合成でも複製を減らします。"},
    {IDC_READS,L"MovieReads",true,{&tradeReads},[]{return convertOriginal!=nullptr;},0,
        L"入力プラグインが書いた画像を、複製せずに受け取ります。対象は YUY2 と 64 ビットの形式です。"},
    {IDC_STILLS,L"CountStills",true,{&countOnce},[]{return stillOriginal!=nullptr;},0,
        L"同じ画像を何か所で使っても 1 枚と数え、VramCacheSize の上限に達して GPU へ送り直すのを防ぎます。"},
    {IDC_MODELS,L"Models",true,{&keepModels},[]{return outputOriginal && modelsRight;},0,
        L"モデルファイルの頂点を毎フレーム作り直しません。三角形 10 万個のモデルで最大約 31 MiB のメモリーを使います。"},
    {IDC_TAGS,L"Tags",true,{&ownTags,&sharedPatterns},[]{return regexOriginal || searchOriginal;},0,
        L"<s60> などの制御文字を探す正規表現を、テキストごとに毎フレーム組み立てるのをやめます。"},
    {IDC_TOLERANT,L"Tolerant",true,{},[]{return true;},0,
        L"AviUtl2 の更新で処理が変わっても、命令の並びが近い関数を探して使います。正常に終了しなかったときは自動で外れます。変更は次に起動したときから反映します。"},
};
Option* option(int id){
    const auto found=std::find_if(std::begin(options),std::end(options),[&](auto& o){return o.id==id;});
    return found==std::end(options)?nullptr:found;
}
bool usable(const Option& o){return o.id==IDC_TOLERANT || (hooks && o.found());}
bool active(const Option& o){return o.chosen && usable(o) && (!o.parent || active(*option(o.parent)));}
void applyOptions(){
    for(const auto& o:options)for(auto flag:o.flags)if(flag)*flag=active(o);
    setWait(yieldWait);
}
// Guessed functions may not do what we think. Leave a mark while they are in use, and stop guessing if the last run
// left it behind.
constexpr wchar_t guessing[]=L"Guessing";
void loadSettings(){
    wchar_t file[32768]{};
    HMODULE self{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&loadSettings),&self);
    const auto n=GetModuleFileNameW(self,file,32768);
    if(!n || n>=32768)return;
    settings=fs::path(file).replace_extension(L".ini");
    for(auto& o:options)o.chosen=GetPrivateProfileIntW(L"PreviewDirect",o.key,o.initial,settings.c_str())!=0;
    auto& chosen=option(IDC_TOLERANT)->chosen;
    if(GetPrivateProfileIntW(L"PreviewDirect",guessing,0,settings.c_str())){
        chosen=false;
        nsb::log(L"PreviewDirect: 寛容モードで動かした前回が正常に終了しなかったため、寛容モードを外しました");
        WritePrivateProfileStringW(L"PreviewDirect",option(IDC_TOLERANT)->key,L"0",settings.c_str());
        WritePrivateProfileStringW(L"PreviewDirect",guessing,nullptr,settings.c_str());
    }
    mayGuess=chosen;
}
void markGuesses(bool running){
    if(!host::Build::functions(avihook::Match::similar).empty())WritePrivateProfileStringW(L"PreviewDirect",guessing,running?L"1":nullptr,settings.c_str());
}
bool saveSettings(){
    bool saved=!settings.empty();
    for(const auto& o:options)saved=saved && WritePrivateProfileStringW(L"PreviewDirect",o.key,o.chosen?L"1":L"0",settings.c_str());
    return saved;
}
}
