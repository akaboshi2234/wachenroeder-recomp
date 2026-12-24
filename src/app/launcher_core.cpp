// launcher_core.cpp - pure model and helpers for the Wachenröder launcher.
#include "app/launcher_core.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <optional>

#include "i18n/json_mini.hpp"
#include "platform/fs.hpp"

namespace wach::app::launcher {

namespace {

constexpr const char* kArtDirName = "launcher";
constexpr const char* kArtSubdir = "art";

}  // namespace

// ---------------------------------------------------------------------------
// Pages and menu
// ---------------------------------------------------------------------------
const char* page_id(Page page) {
    switch (page) {
        case Page::Home: return "home";
        case Page::Prepare: return "prepare";
        case Page::Settings: return "settings";
        case Page::Controls: return "controls";
        case Page::Language: return "language";
        case Page::Saves: return "saves";
        case Page::Music: return "music";
        case Page::About: return "about";
    }
    return "home";
}

bool parse_page(const std::string& id, Page& out) {
    const std::array<std::pair<const char*, Page>, 8> table = {{
        {"home", Page::Home},
        {"prepare", Page::Prepare},
        {"settings", Page::Settings},
        {"controls", Page::Controls},
        {"language", Page::Language},
        {"saves", Page::Saves},
        {"music", Page::Music},
        {"about", Page::About},
    }};
    for (const auto& [name, page] : table) {
        if (id == name) {
            out = page;
            return true;
        }
    }
    return false;
}

const char* page_title_key(Page page) {
    switch (page) {
        case Page::Home: return "home.title";
        case Page::Prepare: return "prepare.title";
        case Page::Settings: return "menu.settings";
        case Page::Controls: return "menu.controls";
        case Page::Language: return "menu.language";
        case Page::Saves: return "menu.saves";
        case Page::Music: return "menu.music";
        case Page::About: return "menu.about";
    }
    return "home.title";
}

const char* menu_label_key(MenuId id) {
    switch (id) {
        case MenuId::Play: return "menu.play";
        case MenuId::Continue: return "menu.continue";
        case MenuId::Settings: return "menu.settings";
        case MenuId::Controls: return "menu.controls";
        case MenuId::Music: return "menu.music";
        case MenuId::Language: return "menu.language";
        case MenuId::Saves: return "menu.saves";
        case MenuId::About: return "menu.about";
        case MenuId::Quit: return "menu.quit";
    }
    return "";
}

std::span<const MenuEntry> home_menu() {
    static constexpr std::array<MenuEntry, 9> kEntries = {{
        {MenuId::Play, "menu.play", "play", true},
        {MenuId::Continue, "menu.continue", "continue", false},
        {MenuId::Settings, "menu.settings", "settings", false},
        {MenuId::Controls, "menu.controls", "controls", false},
        {MenuId::Music, "menu.music", "music", false},
        {MenuId::Language, "menu.language", "language", false},
        {MenuId::Saves, "menu.saves", "saves", false},
        {MenuId::About, "menu.about", "about", false},
        {MenuId::Quit, "menu.quit", "quit", false},
    }};
    return kEntries;
}

// ---------------------------------------------------------------------------
// Built-in translations
// ---------------------------------------------------------------------------
std::span<const UiLocale> ui_locales() {
    static constexpr std::array<UiLocale, 3> kLocales = {{
        {"pt-BR", "Português (Brasil)"},
        {"en-US", "English"},
        {"ja-JP", "日本語"},
    }};
    return kLocales;
}

bool is_ui_locale(const std::string& id) {
    for (const UiLocale& locale : ui_locales()) {
        if (id == locale.id) return true;
    }
    return false;
}

namespace {

struct Translation {
    const char* key;
    const char* pt;
    const char* en;
    const char* ja;
};

// pt-BR is the default interface language; en-US and ja-JP are provided so the
// "Idioma" page can switch the launcher itself, independently of the game text.
const Translation kTranslations[] = {
    {"brand.title", "WACHENRÖDER", "WACHENRÖDER", "WACHENRÖDER"},
    {"brand.subtitle", "R E C O M P I L A D O", "R E C O M P I L E D", "リコンパイル版"},
    {"menu.play", "Jogar", "Play", "プレイ"},
    {"menu.prepare", "Preparar jogo", "Prepare game", "ゲームを準備"},
    {"menu.continue", "Continuar", "Continue", "続きから"},
    {"menu.music", "Música", "Music", "音楽"},
    {"menu.settings", "Configurações", "Settings", "設定"},
    {"menu.controls", "Controles", "Controls", "操作"},
    {"menu.language", "Idioma", "Language", "言語"},
    {"menu.saves", "Partidas salvas", "Saved games", "セーブデータ"},
    {"menu.about", "Sobre", "About", "情報"},
    {"menu.quit", "Sair", "Quit", "終了"},
    {"back", "Voltar", "Back", "戻る"},
    {"status.ready", "Pronto para jogar", "Ready to play", "プレイ準備完了"},
    {"status.unprepared", "Jogo ainda não preparado", "Game not prepared yet", "ゲームはまだ準備されていません"},
    {"status.preparing", "Preparando o jogo…", "Preparing the game…", "ゲームを準備しています…"},
    {"status.failed", "A preparação falhou", "Preparation failed", "準備に失敗しました"},
    {"footer.hint", "Setas / D-pad: navegar    Enter / A: confirmar\nEsc / B: voltar",
     "Arrows / D-pad: navigate    Enter / A: confirm\nEsc / B: back",
     "方向キー / D-pad: 移動    Enter / A: 決定\nEsc / B: 戻る"},
    {"home.caption.source", "Imagem extraída do seu próprio disco", "Image extracted from your own disc",
     "お持ちのディスクから抽出した画像"},
    {"home.caption.fallback", "Sem imagens do disco: emblema do projeto", "No disc images yet: project emblem",
     "ディスク画像なし：プロジェクトのエンブレム"},
    {"home.art.title", "Tela de título", "Title screen", "タイトル画面"},
    {"home.art.prologue", "Prólogo — retratos", "Prologue — portraits", "プロローグ — ポートレート"},
    {"home.art.scene", "Cena do jogo", "Game scene", "ゲームシーン"},
    {"home.lead", "O jogo roda a partir da sua cópia original. Nenhum arquivo do jogo acompanha este pacote.",
     "The game runs from your own copy of the disc. No game files ship with this package.",
     "ゲームはお持ちのディスクから実行されます。このパッケージにゲームデータは含まれません。"},
    {"home.saves_none", "Nenhuma partida salva ainda", "No saved game yet", "セーブデータはまだありません"},
    {"home.pt_status", "Tradução pt-BR: %d%% (%d/%d aprovadas)", "pt-BR translation: %d%% (%d/%d approved)",
     "pt-BR 翻訳：%d%%（%d/%d 承認済み）"},
    {"prepare.title", "Preparar o jogo", "Prepare the game", "ゲームの準備"},
    {"prepare.intro",
     "Escolha a sua cópia original de Wachenröder (arquivo .cue, .bin, .iso ou .chd). A recompilação e a "
     "extração acontecem somente no seu computador, na pasta de dados privada.",
     "Choose your own original Wachenröder dump (.cue, .bin, .iso or .chd). Recompilation and extraction "
     "happen only on your computer, inside the private data folder.",
     "お持ちの Wachenröder のディスク（.cue / .bin / .iso / .chd）を選択してください。再コンパイルと抽出は"
     "このパソコンの非公開データフォルダ内でのみ行われます。"},
    {"prepare.choose", "Escolher disco…", "Choose disc…", "ディスクを選択…"},
    {"prepare.start", "Iniciar preparação", "Start preparation", "準備を開始"},
    {"prepare.rebuild", "Preparar novamente", "Prepare again", "再準備"},
    {"prepare.disc_label", "Arquivo do disco", "Disc file", "ディスクファイル"},
    {"prepare.none", "Nenhum arquivo selecionado", "No file selected", "ファイルが選択されていません"},
    {"prepare.manual_hint", "Se a janela de escolha não abrir, cole ou digite o caminho abaixo:",
     "If the file dialog does not open, paste or type the path below:", "ファイル選択が開かない場合は、下にパスを入力してください："},
    {"prepare.running", "Preparação em andamento…", "Preparation in progress…", "準備中…"},
    {"prepare.done", "Preparação concluída. Pronto para jogar.", "Preparation complete. Ready to play.",
     "準備が完了しました。プレイできます。"},
    {"prepare.needs_disc", "Escolha o arquivo do disco antes de iniciar.", "Choose the disc file before starting.",
     "開始する前にディスクファイルを選択してください。"},
    {"prepare.requirements",
     "Nada do jogo é incluído ou enviado: o disco é lido e processado só neste computador. A primeira preparação "
     "pede um compilador C++20 (g++/clang++ ou Zig), chdman para arquivos .chd, cerca de 1 GB de espaço livre e "
     "alguns minutos.",
     "Nothing from the game is bundled or uploaded: the disc is read and processed only on this computer. The "
     "first preparation needs a C++20 compiler (g++/clang++ or Zig), chdman for .chd files, about 1 GB of free "
     "space and a few minutes.",
     "ゲームのデータは同梱・送信されません。ディスクはこのパソコン内だけで読み込まれ処理されます。初回の準備には "
     "C++20 コンパイラ（g++/clang++ または Zig）、.chd 用の chdman、約 1 GB の空き容量が必要で、数分かかります。"},
    {"prepare.log", "Últimas linhas do registro:", "Last log lines:", "ログの最後："},
    {"prepare.phase.validating", "Validando o disco", "Validating the disc", "ディスクを検証中"},
    {"prepare.phase.cooking", "Preparando a Track 1", "Cooking Track 1", "Track 1 を変換中"},
    {"prepare.phase.extracting", "Extraindo o executável 0;1", "Extracting boot executable 0;1", "0;1 を抽出中"},
    {"prepare.phase.baseline", "Descoberta de blocos (interpretador)", "Discovering blocks (interpreter baseline)", "ブロックを検出中"},
    {"prepare.phase.lifting", "Traduzindo blocos SH-2 para C++", "Lifting SH-2 blocks to C++", "SH-2 ブロックを C++ に変換中"},
    {"prepare.phase.compiling", "Compilando o módulo recompilado", "Compiling the recompiled module", "モジュールをコンパイル中"},
    {"prepare.phase.art", "Extraindo imagens do disco", "Extracting disc artwork", "ディスク画像を抽出中"},
    {"prepare.phase.ready", "Pronto", "Ready", "完了"},
    {"settings.title", "Configurações", "Settings", "設定"},
    {"settings.display", "Tela", "Display", "画面"},
    {"settings.performance", "Desempenho", "Performance", "動作"},
    {"settings.audio", "Áudio", "Audio", "音"},
    {"settings.game_audio_volume", "Volume do jogo", "Game volume", "ゲームの音量"},
    {"settings.game_audio_mute", "Sem som no jogo", "Mute game audio", "ゲームの音を消す"},
    {"settings.data", "Dados e diagnóstico", "Data and diagnostics", "データと診断"},
    {"settings.fullscreen", "Tela cheia ao jogar", "Fullscreen when playing", "プレイ時にフルスクリーン"},
    {"settings.note",
     "As opções de tela e desempenho são aplicadas quando o jogo inicia. Os diagnósticos abaixo mostram o estado da "
     "pasta de dados.",
     "Display and performance options are applied when the game starts. The diagnostics below show the state of the "
     "data folder.",
     "画面と動作の設定はゲーム起動時に適用されます。下の診断はデータフォルダの状態を表示します。"},
    {"settings.aspect", "Proporção", "Aspect ratio", "画面比率"},
    {"settings.native", "Original", "Native", "原寸比"},
    {"settings.stretch", "Esticar", "Stretch", "引き伸ばす"},
    {"settings.speed", "F3 · Acelerar", "F3 · Fast-forward", "F3 · 早送り"},
    {"settings.rewind", "F2 · Voltar no tempo", "F2 · Rewind", "F2 · 巻き戻し"},
    {"settings.states", "Salvar estados: automático e atalhos", "Save states: autosave and shortcuts", "ステート保存：自動とホットキー"},
    {"controls.reset", "Restaurar padrões", "Restore defaults", "初期設定に戻す"},
    {"controls.bind", "Clique e pressione a tecla. Esc cancela. Se a tecla já estiver em uso, os comandos são trocados. No controle, escolha o botão na lista.", "Click and press a key. Esc cancels. If the key is already in use, the actions are swapped. On a gamepad, pick the button from the list.", "クリックしてキーを押す。Escで中止。使用中のキーは割り当てが交換されます。ゲームパッドは一覧からボタンを選びます。"},
    {"settings.data_dir", "Pasta de dados", "Data folder", "データフォルダ"},
    {"settings.open_folder", "Abrir pasta de dados", "Open data folder", "データフォルダを開く"},
    {"settings.art_status", "Imagens do disco no launcher", "Disc images in the launcher", "ランチャーのディスク画像"},
    {"settings.module_present", "Módulo recompilado: presente", "Recompiled module: present", "再コンパイルモジュール：あり"},
    {"settings.module_absent", "Módulo recompilado: ausente", "Recompiled module: missing", "再コンパイルモジュール：なし"},
    {"settings.version", "Versão", "Version", "バージョン"},
    {"controls.title", "Controles", "Controls", "操作"},
    {"controls.launcher", "Navegação do launcher", "Launcher navigation", "ランチャーの操作"},
    {"controls.game", "Controles do jogo", "Game controls", "ゲームの操作"},
    {"controls.column.action", "Ação", "Action", "操作"},
    {"controls.column.keyboard", "Teclado", "Keyboard", "キーボード"},
    {"controls.column.gamepad", "Controle", "Gamepad", "ゲームパッド"},
    {"controls.note", "F5: salvar no slot 2. F9: carregar o slot 2. F6/F10: escolher onde salvar ou carregar. Use as setas e Enter. O launcher aceita mouse.",
     "F5/F9: save/load slot 2. F6/F10: choose a save/load slot with arrows and Enter. The launcher also accepts the mouse.",
     "F5/F9：スロット2にセーブ／ロード。F6/F10：矢印キーとEnterでスロットを選択。ランチャーはマウスにも対応しています。"},
    {"controls.move", "Mover seleção", "Move selection", "選択を移動"},
    {"controls.confirm", "Confirmar", "Confirm", "決定"},
    {"controls.back", "Voltar / página anterior", "Back / previous page", "戻る / 前のページ"},
    {"controls.game.move", "Mover cursor / personagem", "Move cursor / character", "カーソル・キャラクターを移動"},
    {"controls.game.menu", "Abrir menu", "Open menu", "メニューを開く"},
    {"controls.game.abc", "Botões A B C", "A B C buttons", "A B C ボタン"},
    {"controls.game.xyz", "Botões X Y Z", "X Y Z buttons", "X Y Z ボタン"},
    {"controls.game.lr", "Botões L R", "L R buttons", "L R ボタン"},
    {"controls.game.quit", "Sair do jogo", "Quit the game", "ゲームを終了"},
    {"key.arrows", "Setas", "Arrows", "方向キー"},
    {"key.arrows4", "↑ ↓ ← →", "↑ ↓ ← →", "↑ ↓ ← →"},
    {"key.enter_space", "Enter / Espaço", "Enter / Space", "Enter / スペース"},
    {"key.enter", "Enter", "Enter", "Enter"},
    {"key.esc_back", "Esc / Backspace", "Esc / Backspace", "Esc / Backspace"},
    {"key.esc", "Esc", "Esc", "Esc"},
    {"key.zxc", "Z X C", "Z X C", "Z X C"},
    {"key.asd", "A S D", "A S D", "A S D"},
    {"key.qe", "Q E", "Q E", "Q E"},
    {"pad.dpad", "D-pad / Analógico", "D-pad / Stick", "D-pad / スティック"},
    {"pad.start", "Start", "Start", "Start"},
    {"pad.a", "A (Sul)", "A (South)", "A（下）"},
    {"pad.b", "B (Leste)", "B (East)", "B（右）"},
    {"pad.abc", "A (Sul) B (Leste) C (R1)", "A (South) B (East) C (R1)", "A（下）B（右）C（R1）"},
    {"pad.xyz", "X (Oeste) Y (Norte) Z (L1)", "X (West) Y (North) Z (L1)", "X（左）Y（上）Z（L1）"},
    {"pad.lr", "L2 R2", "L2 R2", "L2 R2"},
    {"pad.guide", "Guide / Select", "Guide / Select", "Guide / Select"},
    {"pad.button", "Botão %d", "Button %d", "ボタン %d"},
    {"language.title", "Idioma", "Language", "言語"},
    {"language.ui", "Idioma do launcher", "Launcher language", "ランチャーの言語"},
    {"language.game", "Idioma dos textos do jogo", "Game text language", "ゲームテキストの言語"},
    {"language.ui_note", "A interface do launcher muda imediatamente.", "The launcher interface changes immediately.",
     "ランチャーの表示はすぐに切り替わります。"},
    {"language.game_note",
     "O idioma escolhido é enviado ao jogo ao iniciar. As tabelas de texto ficam na pasta strings do pacote "
     "(ja-JP, en-US, pt-BR).",
     "The selected language is passed to the game at start. Text tables live in the package strings folder "
     "(ja-JP, en-US, pt-BR).",
     "選択した言語は起動時にゲームへ渡されます。テキストテーブルはパッケージの strings フォルダにあります"
     "（ja-JP / en-US / pt-BR）。"},
    {"language.pt", "Português (Brasil)", "Português (Brasil)", "ポルトガル語（ブラジル）"},
    {"language.en", "English", "English", "英語"},
    {"language.ja", "日本語", "日本語", "日本語"},
    {"language.ai_notice",
     "A tradução para português do Brasil foi feita com auxílio de inteligência artificial (IA) e revisada. Textos "
     "desenhados como imagem e telas ainda não mapeadas continuam em japonês.",
     "The Brazilian Portuguese translation was made with the help of artificial intelligence (AI) and reviewed. Text "
     "drawn as images and screens not yet mapped still appear in Japanese.",
     "ブラジルポルトガル語の翻訳は人工知能（AI）の支援で作成し、レビュー済みです。画像として描かれたテキストや未対応の画面は日本語のままです。"},
    {"language.pt_status", "Tradução pt-BR: %d de %d entradas aprovadas (%d%%)",
     "pt-BR translation: %d of %d entries approved (%d%%)", "pt-BR 翻訳：%d / %d 件承認済み（%d%%）"},
    {"language.shared_save", "As partidas salvas são compartilhadas entre os idiomas.",
     "Saved games are shared between languages.", "セーブデータは言語間で共有されます。"},
    {"saves.title", "Partidas salvas", "Saved games", "セーブデータ"},
    {"saves.empty",
     "Nenhuma partida salva ainda. Ao jogar, os arquivos ficam na pasta saves da sua pasta de dados.",
     "No saved games yet. When you play, files are kept in the saves folder of your data folder.",
     "セーブデータはまだありません。プレイするとデータフォルダの saves に保存されます。"},
    {"saves.name", "Arquivo", "File", "ファイル"},
    {"saves.size", "Tamanho", "Size", "サイズ"},
    {"saves.modified", "Modificado", "Modified", "更新日時"},
    {"saves.refresh", "Atualizar", "Refresh", "更新"},
    {"saves.auto", "Automático", "Automatic", "自動"},
    {"saves.manual", "Manual", "Manual", "手動"},
    {"saves.empty_slot", "vazio", "empty", "空き"},
    {"saves.load", "Carregar", "Load", "ロード"},
    {"saves.recovered", "cópia de segurança", "backup copy", "バックアップ"},
    {"saves.frame", "Quadro %u", "Frame %u", "フレーム %u"},
    {"saves.slot_label", "Slot %d · %s", "Slot %d · %s", "スロット %d · %s"},
    {"saves.files_title", "Outros arquivos na pasta saves", "Other files in the saves folder", "saves フォルダのその他のファイル"},
    {"saves.note",
     "Slot 1: automático, gerado pelo jogo (só carregar). Slots 2 a 10: manuais. No jogo: F5/F9 salvam e carregam o slot 2; F6/F10 escolhem outro slot.",
     "Slot 1: automatic, generated by the game (load only). Slots 2–10: manual. In game: F5/F9 save and load slot 2; F6/F10 pick another slot.",
     "スロット1：自動（ゲームが作成、ロードのみ）。2～10：手動。ゲーム内：F5/F9 でスロット2にセーブ／ロード、F6/F10 でスロットを選択。"},
    {"notice.game_closed", "O jogo foi encerrado. Partidas salvas foram atualizadas.", "The game has exited. Saved games were refreshed.",
     "ゲームを終了しました。セーブデータを更新しました。"},
    {"notice.game_failed", "Não foi possível iniciar o jogo.", "Could not start the game.", "ゲームを起動できませんでした。"},
    {"notice.continue_missing", "Nenhuma partida salva para continuar.", "No saved game to continue from.", "続きから再開するセーブデータがありません。"},
    {"notice.prepare_failed", "A preparação falhou. Veja as últimas linhas do registro.", "Preparation failed. See the last log lines.",
     "準備に失敗しました。ログの最後を確認してください。"},
    {"prepare.phase.music", "Extraindo músicas do disco", "Extracting music from disc", "ディスクから音楽を抽出中"},
    {"music.caption.playing", "Tocando agora", "Now playing", "再生中"},
    {"music.caption.paused", "Pausado", "Paused", "一時停止"},
    {"music.caption.selected", "Selecionada", "Selected", "選択中"},
    {"music.composer", "Compositor(es)", "Composer(s)", "作曲"},
    {"music.unknown_composer", "Não confirmado", "Unconfirmed", "未確認"},
    {"music.play", "Reproduzir", "Play", "再生"},
    {"music.pause", "Pausar", "Pause", "一時停止"},
    {"music.prev", "Anterior", "Previous", "前へ"},
    {"music.next", "Próxima", "Next", "次へ"},
    {"music.repeat.off_label", "Repetir: desligada", "Repeat: off", "リピート：オフ"},
    {"music.repeat.all_label", "Repetir: todas", "Repeat: all", "リピート：すべて"},
    {"music.repeat.one_label", "Repetir: uma", "Repeat: one", "リピート：1曲"},
    {"music.shuffle.off_label", "Aleatório: desligado", "Shuffle: off", "シャッフル：オフ"},
    {"music.shuffle.on_label", "Aleatório: ligado", "Shuffle: on", "シャッフル：オン"},
    {"music.volume", "Volume", "Volume", "音量"},
    {"music.volume_fmt", "Volume: %d%%", "Volume: %d%%", "音量：%d%%"},
    {"music.playlist", "Playlist", "Playlist", "プレイリスト"},
    {"music.playlist_hint",
     "Setas / D-pad: percorrer e ajustar controles    Enter / A: tocar a faixa    Esc / B: voltar",
     "Arrows / D-pad: browse and adjust controls    Enter / A: play the track    Esc / B: back",
     "方向キー / D-pad: 移動・調整    Enter / A: 曲を再生    Esc / B: 戻る"},
    {"music.short_section", "Faixas curtas do arquivo BGM (sem título oficial)",
     "Short cues from the BGM archive (no official title)", "BGM ファイルの短い曲（公式タイトルなし）"},
    {"music.empty", "Nenhuma música na playlist. Extraia as músicas da sua cópia original para começar.",
     "No music in the playlist yet. Extract the music from your own disc copy to start.",
     "プレイリストに曲がありません。お持ちのディスクから音楽を抽出してください。"},
    {"music.selected_hint", "Escolha uma faixa e pressione Enter ou A para tocar.",
     "Choose a track and press Enter or A to play it.", "曲を選んで Enter / A で再生します。"},
    {"music.library.count", "%d faixas disponíveis na biblioteca local", "%d tracks available in the local library",
     "ローカルライブラリに %d 曲あります"},
    {"music.library.partial", "Biblioteca incompleta: %d de %d faixas disponíveis. Extraia ou repare pela sua cópia original.",
     "Incomplete library: %d of %d tracks available. Extract or repair it from your own disc copy.",
     "ライブラリが不完全です：%d / %d 曲利用可能。ディスクから抽出・修復してください。"},
    {"music.extract.intro",
     "A biblioteca local é extraída da sua cópia original: 51 faixas de BGM em CRI ADX (BGM.ACX), 41 faixas curtas do "
     "mesmo arquivo e 3 músicas CD-DA (faixas 3–5). Vozes (VOICE.ACX), efeitos (SE_ALL/SOUND.HED) e o aviso CD-DA "
     "(faixa 2) ficam de fora; não há música sequenciada neste título. Tudo fica na sua pasta de dados privada, nunca "
     "no Git nem no pacote.",
     "The local library is extracted from your own disc copy: 51 BGM tracks in CRI ADX (BGM.ACX), 41 short cues from "
     "the same archive and 3 CD-DA songs (tracks 3–5). Voices (VOICE.ACX), effects (SE_ALL/SOUND.HED) and the CD-DA "
     "warning (track 2) are left out; this title has no sequenced music. Everything stays in your private data "
     "folder, never in Git or the package.",
     "ローカルライブラリはお持ちのディスクから抽出します：CRI ADX の BGM 51 曲（BGM.ACX）、同ファイルの短い曲 41 曲、"
     "CD-DA の曲 3 曲（トラック 3～5）。ボイス（VOICE.ACX）、効果音（SE_ALL/SOUND.HED）、CD 警告（トラック 2）は含めません。"
     "この作品にシーケンス音楽はありません。データは非公開フォルダのみに保存され、Git やパッケージには入りません。"},
    {"music.extract.running", "Extraindo músicas do disco…", "Extracting music from disc…", "ディスクから音楽を抽出中…"},
    {"music.extract.start", "Extrair músicas do disco", "Extract music from disc", "ディスクから音楽を抽出"},
    {"music.extract.done", "Músicas extraídas. A playlist está pronta.", "Music extracted. The playlist is ready.",
     "音楽を抽出しました。プレイリストの準備ができました。"},
    {"music.credit.confirmed", "Crédito oficial por faixa: Ian McDonald (lista de faixas do disco, Sega Retro)",
     "Official per-track credit: Ian McDonald (game-disc track list, Sega Retro)",
     "公式クレジット（曲別）：Ian McDonald（ゲームディスクのトラックリスト、Sega Retro）"},
    {"music.credit.main_theme",
     "Tema principal: Ian McDonald (créditos do jogo); título da OST associado por ordem/duração",
     "Main theme: Ian McDonald (game credits); OST title matched by order/duration",
     "メインテーマ：Ian McDonald（ゲームクレジット）。タイトルは順序・長さによる対応"},
    {"music.credit.arrangement",
     "Arranjo do Prelúdio BWV 846 de J. S. Bach; arranjador não nomeado; título associado por ordem/duração",
     "Arrangement of J. S. Bach's Prelude BWV 846; arranger unnamed; title matched by order/duration",
     "J. S. バッハ BWV 846 の編曲。編曲者不明。タイトルは順序・長さによる対応"},
    {"music.credit.collective",
     "Crédito coletivo de BGM; título da OST associado por ordem/duração, não é mapa oficial por faixa",
     "Collective BGM credit; OST title matched by order/duration, not an official per-track map",
     "BGM の集合クレジット。タイトルは順序・長さによる対応で、公式の曲別対応表ではありません"},
    {"music.credit.unconfirmed", "Título e crédito não confirmados nas fontes oficiais",
     "Title and credit not confirmed in official sources", "タイトルとクレジットは公式情報で未確認です"},
    {"notice.music_play_failed", "Não foi possível reproduzir a faixa.", "Could not play the track.",
     "曲を再生できませんでした。"},
    {"notice.music_extract_failed", "A extração das músicas falhou. O jogo continua funcionando normalmente.",
     "Music extraction failed. The game keeps working normally.", "音楽の抽出に失敗しました。ゲームは通常どおり動作します。"},
    {"notice.music_extract_done", "Músicas extraídas com sucesso.", "Music extracted successfully.", "音楽を抽出しました。"},
    {"about.title", "Sobre", "About", "情報"},
    {"about.tagline",
     "Port para PC feito por fãs do Wachenröder de Sega Saturn (1998), um projeto de preservação sem fins comerciais.",
     "Fan-made PC port of the 1998 Sega Saturn game Wachenröder, a non-commercial preservation project.",
     "1998 年のセガサターン用『ヴァッヘンローダー』を対象にした、非営利のファン制作 PC 移植・保存プロジェクトです。"},
    {"about.credits", "Créditos", "Credits", "クレジット"},
    {"about.game",
     "Wachenröder (ウォーヘンローダー) — Sega Saturn, Japão, 1998. Série GS-9183. Publicado pela SEGA; "
     "desenvolvido pela TNS (registros da comunidade). Todos os direitos sobre o jogo, personagens, música e textos "
     "pertencem aos seus respectivos detentores.",
     "Wachenröder (ウォーヘンローダー) — Sega Saturn, Japan, 1998. Serial GS-9183. Published by SEGA; developed by "
     "TNS (community records). All rights to the game, characters, music and text belong to their respective owners.",
     "『ヴァッヘンローダー』— セガサターン、日本、1998 年。型番 GS-9183。発売は SEGA、開発は TNS（コミュニティ記録）。"
     "ゲーム・キャラクター・音楽・テキストの権利はそれぞれの権利者に帰属します。"},
    {"about.music",
     "Música: Ian McDonald (tema principal e faixas CD-DA) e Takayuki Negishi, Studio PJ (Kennosuke Suemura) e "
     "T's MUSIC (Satoshi Miyashita, CHAMY) nas faixas BGM. Créditos por faixa na página Música.",
     "Music: Ian McDonald (main theme and CD-DA tracks) and Takayuki Negishi, Studio PJ (Kennosuke Suemura) and "
     "T's MUSIC (Satoshi Miyashita, CHAMY) on BGM tracks. Per-track credits are on the Music page.",
     "音楽：Ian McDonald（メインテーマと CD-DA 曲）、BGM は Takayuki Negishi、Studio PJ（Kennosuke Suemura）、"
     "T's MUSIC（Satoshi Miyashita、CHAMY）。曲ごとのクレジットは音楽ページにあります。"},
    {"about.disclaimer",
     "Projeto não oficial, sem vínculo nem endosso da SEGA. Nenhum arquivo do jogo acompanha este pacote: o launcher "
     "usa apenas a sua cópia original do disco.",
     "Unofficial project, not affiliated with or endorsed by SEGA. No game files ship with this package: the launcher "
     "only uses your own original disc copy.",
     "非公式プロジェクトであり、SEGA との提携・承認関係はありません。このパッケージにゲームファイルは含まれず、"
     "ランチャーはお持ちのオリジナルディスクのみを使用します。"},
    {"about.tools",
     "Tecnologia: SDL3 (licença zlib), Dear ImGui (licença MIT) e ferramentas em Python. Veja docs/credits.md no "
     "repositório para as referências e fontes.",
     "Technology: SDL3 (zlib license), Dear ImGui (MIT license) and Python tools. See docs/credits.md in the "
     "repository for references and sources.",
     "技術：SDL3（zlib ライセンス）、Dear ImGui（MIT ライセンス）、Python ツール。参照・出典はリポジトリの "
     "docs/credits.md にあります。"},
    {"about.shortcuts", "Atalhos no jogo", "In-game shortcuts", "ゲーム内ショートカット"},
    {"about.shortcut.rewind", "Voltar no tempo (segure)", "Rewind (hold)", "巻き戻し（押し続ける）"},
    {"about.shortcut.fast", "Acelerar (segure)", "Fast-forward (hold)", "早送り（押し続ける）"},
    {"about.shortcut.save", "Salvar no slot 2 / escolher outro slot", "Save to slot 2 / choose another slot",
     "スロット2にセーブ／別スロットを選択"},
    {"about.shortcut.load", "Carregar o slot 2 / escolher outro slot", "Load slot 2 / choose another slot",
     "スロット2をロード／別スロットを選択"},
    {"about.shortcut.quit", "Sair do jogo", "Quit the game", "ゲームを終了"},
    {"about.github", "GitHub do projeto", "Project on GitHub", "GitHub リポジトリ"},
    {"about.github_hint", "Código-fonte, notas e atualizações.", "Source code, notes and updates.", "ソースコード・記事・更新情報。"},
    {"home.title", "Wachenröder", "Wachenröder", "ヴァッヘンローダー"},
};

const Translation* find_translation(const char* key) {
    for (const Translation& entry : kTranslations) {
        if (std::strcmp(entry.key, key) == 0) return &entry;
    }
    return nullptr;
}

}  // namespace

const char* tr(const std::string& locale, const char* key) {
    const Translation* entry = find_translation(key);
    if (entry == nullptr) return key;
    if (locale == "pt-BR") return entry->pt;
    if (locale == "ja-JP") return entry->ja;
    return entry->en;
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
std::string launcher_config_path(const std::string& data_dir) { return fs::resolve_path(data_dir, "launcher.json"); }

namespace {

std::string json_quote(const std::string& text) {
    std::string out = "\"";
    for (const char raw : text) {
        const unsigned char ch = static_cast<unsigned char>(raw);
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                    out += buffer;
                } else {
                    out.push_back(raw);
                }
                break;
        }
    }
    out += '"';
    return out;
}

}  // namespace

bool load_config(const std::string& path, Config& out, std::string* error) {
    out = Config{};
    if (!fs::is_regular_file(path)) return true;
    std::string text;
    std::string read_error;
    if (!fs::read_text_file(path, text, &read_error)) {
        if (error != nullptr) *error = read_error;
        return false;
    }
    i18n::Json root;
    std::string parse_error;
    if (!i18n::parse_json(text, root, &parse_error) || !root.is_object()) {
        if (error != nullptr) *error = "launcher config: " + (parse_error.empty() ? "not a JSON object" : parse_error);
        return false;
    }
    // Versioned profile: accept v1 (v0.1) and v2 (current); v1 is migrated in
    // memory (missing keys keep defaults and the result is normalized to v2).
    if (const i18n::Json* schema = root.find("schema"); schema != nullptr) {
        if (!schema->is_string()) {
            if (error != nullptr) *error = "launcher config: 'schema' must be a string";
            return false;
        }
        const std::string& version = schema->as_string();
        if (version != kLegacyConfigSchema && version != kConfigSchema) {
            if (error != nullptr) {
                *error = "launcher config: unsupported schema '" + version + "' (supported: wach.launcher/1, wach.launcher/2)";
            }
            return false;
        }
    }
    if (const i18n::Json* value = root.find("ui_language"); value != nullptr && value->is_string()) {
        if (is_ui_locale(value->as_string())) out.ui_language = value->as_string();
    }
    if (const i18n::Json* value = root.find("game_language"); value != nullptr && value->is_string()) {
        const std::string& language = value->as_string();
        if (language == "ja-JP" || language == "en-US" || language == "pt-BR") out.game_language = language;
    }
    if (const i18n::Json* value = root.find("fullscreen"); value != nullptr && value->is_bool()) {
        out.fullscreen = value->as_bool();
    }
    if (const i18n::Json* value = root.find("vsync"); value != nullptr && value->is_bool()) out.vsync = value->as_bool();
    auto read_flag = [&](const char* key, bool& value) {
        if (const i18n::Json* item = root.find(key); item != nullptr && item->is_bool()) value = item->as_bool();
    };
    read_flag("nearest", out.nearest);
    read_flag("integer_scale", out.integer_scale);
    read_flag("rewind", out.rewind);
    read_flag("states", out.states);
    if (const i18n::Json* value = root.find("aspect"); value != nullptr && value->is_string()) {
        const std::string& aspect = value->as_string();
        if (aspect == "native" || aspect == "4:3" || aspect == "stretch") out.aspect = aspect;
    }
    if (const i18n::Json* value = root.find("speed"); value != nullptr && value->is_number()) {
        const int speed = static_cast<int>(value->as_number());
        if (value->as_number() == speed && (speed == 2 || speed == 4)) out.speed = speed;
    }
    auto read_bindings = [&](const char* key, platform::Bindings& out_map, bool keyboard) {
        const i18n::Json* value = root.find(key);
        if (value == nullptr || !value->is_array() || value->items().size() != out_map.size()) return;
        platform::Bindings parsed{};
        for (std::size_t i = 0; i < parsed.size(); ++i) {
            const i18n::Json& item = value->items()[i];
            if (!item.is_number()) return;
            const int code = static_cast<int>(item.as_number());
            if (item.as_number() != code) return;
            if (keyboard ? !platform::allowed_key(code) : (code < platform::right_trigger || code >= 26)) return;
            if (std::find(parsed.begin(), parsed.begin() + static_cast<std::ptrdiff_t>(i), code) !=
                parsed.begin() + static_cast<std::ptrdiff_t>(i)) return;
            parsed[i] = code;
        }
        out_map = parsed;
    };
    read_bindings("keys", out.keys, true);
    read_bindings("pads", out.pads, false);
    if (const i18n::Json* value = root.find("music_volume"); value != nullptr && value->is_number()) {
        out.music_volume = std::clamp(static_cast<int>(value->as_number() + 0.5), 0, 100);
    }
    if (const i18n::Json* value = root.find("music_shuffle"); value != nullptr && value->is_bool()) {
        out.music_shuffle = value->as_bool();
    }
    if (const i18n::Json* value = root.find("music_repeat"); value != nullptr && value->is_string()) {
        if (value->as_string() == "off" || value->as_string() == "all" || value->as_string() == "one") {
            out.music_repeat = value->as_string();
        }
    }
    if (const i18n::Json* value = root.find("music_track"); value != nullptr && value->is_number()) {
        const int track = static_cast<int>(value->as_number() + 0.5);
        if (track >= -1 && track < 10000) out.music_track = track;
    }
    if (const i18n::Json* value = root.find("game_audio_volume"); value != nullptr && value->is_number()) {
        out.game_audio_volume = std::clamp(static_cast<int>(value->as_number() + 0.5), 0, 100);
    }
    if (const i18n::Json* value = root.find("game_audio_mute"); value != nullptr && value->is_bool()) {
        out.game_audio_mute = value->as_bool();
    }
    return true;
}

bool save_config(const std::string& path, const Config& cfg, std::string* error) {
    std::string text;
    text += "{\n";
    text += "  \"schema\": " + json_quote(kConfigSchema) + ",\n";
    text += "  \"ui_language\": " + json_quote(cfg.ui_language) + ",\n";
    text += "  \"game_language\": " + json_quote(cfg.game_language) + ",\n";
    text += std::string("  \"fullscreen\": ") + (cfg.fullscreen ? "true" : "false") + ",\n";
    text += std::string("  \"vsync\": ") + (cfg.vsync ? "true" : "false") + ",\n";
    auto write_flag = [&](const char* key, bool value) {
        text += "  \"" + std::string(key) + "\": ";
        text += value ? "true" : "false";
        text += ",\n";
    };
    write_flag("nearest", cfg.nearest);
    write_flag("integer_scale", cfg.integer_scale);
    write_flag("rewind", cfg.rewind);
    write_flag("states", cfg.states);
    text += "  \"aspect\": " + json_quote(cfg.aspect) + ",\n";
    text += "  \"speed\": " + std::to_string(cfg.speed == 4 ? 4 : 2) + ",\n";
    auto write_bindings = [&](const char* key, const platform::Bindings& map) {
        text += "  \"" + std::string(key) + "\": [";
        for (std::size_t i = 0; i < map.size(); ++i) {
            if (i) text += ", ";
            text += std::to_string(map[i]);
        }
        text += "],\n";
    };
    write_bindings("keys", cfg.keys);
    write_bindings("pads", cfg.pads);
    text += "  \"music_volume\": " + std::to_string(std::clamp(cfg.music_volume, 0, 100)) + ",\n";
    text += std::string("  \"music_shuffle\": ") + (cfg.music_shuffle ? "true" : "false") + ",\n";
    text += "  \"music_repeat\": " + json_quote(cfg.music_repeat == "off" || cfg.music_repeat == "one" ? cfg.music_repeat
                                                                                                  : "all") + ",\n";
    text += "  \"music_track\": " + std::to_string(cfg.music_track) + ",\n";
    text += "  \"game_audio_volume\": " + std::to_string(std::clamp(cfg.game_audio_volume, 0, 100)) + ",\n";
    text += "  \"game_audio_mute\": " + std::string((cfg.game_audio_mute ? "true" : "false")) + "\n";
    text += "}\n";
    if (!fs::ensure_parent_directory(path, error)) return false;
    const std::string tmp = path + ".tmp";
    if (!fs::write_text_file(tmp, text, error)) return false;
    return fs::replace_file(tmp, path, error);
}

// ---------------------------------------------------------------------------
// Artwork slots and PPM
// ---------------------------------------------------------------------------
std::span<const ArtSlot> art_slots() {
    static constexpr std::array<ArtSlot, 3> kSlots = {{
        {"title", "title.ppm", "home.art.title"},
        {"prologue", "prologue.ppm", "home.art.prologue"},
        {"scene", "scene.ppm", "home.art.scene"},
    }};
    return kSlots;
}

std::string art_directory(const std::string& data_dir) {
    return fs::resolve_path(fs::resolve_path(data_dir, kArtDirName), kArtSubdir);
}

std::vector<std::string> find_art(const std::string& data_dir) {
    std::vector<std::string> found;
    const std::string dir = art_directory(data_dir);
    for (const ArtSlot& slot : art_slots()) {
        const std::string path = fs::resolve_path(dir, slot.filename);
        if (fs::is_regular_file(path)) found.push_back(path);
    }
    return found;
}

namespace {

class PpmReader {
public:
    explicit PpmReader(std::span<const u8> bytes) : bytes_(bytes) {}

    // Reads the next whitespace-delimited token, skipping '#' comments.
    bool token(std::string& out) {
        out.clear();
        while (true) {
            if (!skip_ws_and_comments()) return false;
            if (pos_ >= bytes_.size()) return false;
            while (pos_ < bytes_.size() && !is_space(bytes_[pos_]) && bytes_[pos_] != '#') {
                out.push_back(static_cast<char>(bytes_[pos_++]));
            }
            return true;
        }
    }

    // Consumes the single whitespace separator that ends the header.
    bool finish_header() {
        if (pos_ >= bytes_.size() || !is_space(bytes_[pos_])) return false;
        const u8 first = bytes_[pos_++];
        if (first == '\r' && pos_ < bytes_.size() && bytes_[pos_] == '\n') ++pos_;
        return true;
    }

    std::span<const u8> rest() const { return bytes_.subspan(pos_); }

private:
    static bool is_space(u8 ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f'; }

    bool skip_ws_and_comments() {
        while (pos_ < bytes_.size()) {
            if (is_space(bytes_[pos_])) {
                ++pos_;
            } else if (bytes_[pos_] == '#') {
                while (pos_ < bytes_.size() && bytes_[pos_] != '\n') ++pos_;
            } else {
                return true;
            }
        }
        return false;
    }

    std::span<const u8> bytes_;
    std::size_t pos_ = 0;
};

bool parse_int_token(const std::string& token, int& out) {
    if (token.empty() || token.size() > 9) return false;
    int value = 0;
    for (char ch : token) {
        if (ch < '0' || ch > '9') return false;
        value = value * 10 + (ch - '0');
    }
    out = value;
    return true;
}

}  // namespace

bool decode_ppm(std::span<const u8> bytes, Image& out, std::string* error) {
    out = Image{};
    PpmReader reader(bytes);
    std::string magic, width_token, height_token, maxval_token;
    if (!reader.token(magic) || magic != "P6") {
        if (error != nullptr) *error = "not a binary PPM (expected P6)";
        return false;
    }
    if (!reader.token(width_token) || !reader.token(height_token) || !reader.token(maxval_token)) {
        if (error != nullptr) *error = "truncated PPM header";
        return false;
    }
    int width = 0, height = 0, maxval = 0;
    if (!parse_int_token(width_token, width) || !parse_int_token(height_token, height) ||
        !parse_int_token(maxval_token, maxval) || width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        if (error != nullptr) *error = "invalid PPM dimensions";
        return false;
    }
    if (maxval != 255) {
        if (error != nullptr) *error = "unsupported PPM maxval (only 255 is accepted)";
        return false;
    }
    if (!reader.finish_header()) {
        if (error != nullptr) *error = "missing whitespace after PPM header";
        return false;
    }
    const std::size_t expected = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3;
    const std::span<const u8> pixels = reader.rest();
    if (pixels.size() < expected) {
        if (error != nullptr) *error = "truncated PPM pixel data";
        return false;
    }
    out.width = width;
    out.height = height;
    out.rgb.assign(pixels.begin(), pixels.begin() + static_cast<std::ptrdiff_t>(expected));
    return true;
}

bool load_ppm(const std::string& path, Image& out, std::string* error) {
    std::vector<u8> bytes;
    std::string read_error;
    if (!fs::read_binary_file(path, bytes, &read_error)) {
        if (error != nullptr) *error = read_error;
        return false;
    }
    return decode_ppm(bytes, out, error);
}

bool write_ppm(const std::string& path, int width, int height, std::span<const u8> rgb, std::string* error) {
    if (width <= 0 || height <= 0 || rgb.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3) {
        if (error != nullptr) *error = "write_ppm: invalid dimensions or pixel count";
        return false;
    }
    if (!fs::ensure_parent_directory(path, error)) return false;
    std::string header = "P6\n" + std::to_string(width) + " " + std::to_string(height) + "\n255\n";
    std::vector<u8> bytes(header.begin(), header.end());
    const std::size_t pixel_bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3;
    bytes.insert(bytes.end(), rgb.begin(), rgb.begin() + static_cast<std::ptrdiff_t>(pixel_bytes));
    return fs::write_binary_file(path, bytes, error);
}

// ---------------------------------------------------------------------------
// PNG writer (stored DEFLATE, RGB8)
// ---------------------------------------------------------------------------
namespace {

u32 crc32_update(u32 crc, const u8* data, std::size_t size) {
    static const std::array<u32, 256> table = [] {
        std::array<u32, 256> values{};
        for (u32 n = 0; n < 256; ++n) {
            u32 c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            values[n] = c;
        }
        return values;
    }();
    for (std::size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc;
}

u32 adler32_update(u32 adler, const u8* data, std::size_t size) {
    u32 a = adler & 0xFFFFu;
    u32 b = (adler >> 16) & 0xFFFFu;
    for (std::size_t i = 0; i < size; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void append_be32(std::vector<u8>& out, u32 value) {
    out.push_back(static_cast<u8>(value >> 24));
    out.push_back(static_cast<u8>(value >> 16));
    out.push_back(static_cast<u8>(value >> 8));
    out.push_back(static_cast<u8>(value));
}

void append_chunk(std::vector<u8>& out, const char type[4], const std::vector<u8>& data) {
    append_be32(out, static_cast<u32>(data.size()));
    const std::size_t type_start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    const u32 crc = crc32_update(0xFFFFFFFFu, out.data() + type_start, 4 + data.size()) ^ 0xFFFFFFFFu;
    append_be32(out, crc);
}

}  // namespace

bool write_png(const std::string& path, int width, int height, std::span<const u8> rgba, std::string* error) {
    if (width <= 0 || height <= 0 ||
        rgba.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
        if (error != nullptr) *error = "write_png: invalid dimensions or pixel count";
        return false;
    }
    // Raw scanlines: filter 0 + RGB triples (strip alpha).
    const std::size_t stride = static_cast<std::size_t>(width) * 3 + 1;
    std::vector<u8> raw(stride * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y) {
        u8* row = raw.data() + stride * static_cast<std::size_t>(y);
        row[0] = 0;
        for (int x = 0; x < width; ++x) {
            const u8* src = rgba.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4;
            row[1 + static_cast<std::size_t>(x) * 3 + 0] = src[0];
            row[1 + static_cast<std::size_t>(x) * 3 + 1] = src[1];
            row[1 + static_cast<std::size_t>(x) * 3 + 2] = src[2];
        }
    }
    // zlib stream with stored (uncompressed) DEFLATE blocks.
    std::vector<u8> zlib;
    zlib.push_back(0x78);
    zlib.push_back(0x01);
    std::size_t offset = 0;
    do {
        const std::size_t chunk = std::min<std::size_t>(65535, raw.size() - offset);
        const bool final = offset + chunk == raw.size();
        zlib.push_back(final ? 0x01 : 0x00);
        zlib.push_back(static_cast<u8>(chunk & 0xFF));
        zlib.push_back(static_cast<u8>((chunk >> 8) & 0xFF));
        const u16 nlen = static_cast<u16>(~static_cast<u16>(chunk));
        zlib.push_back(static_cast<u8>(nlen & 0xFF));
        zlib.push_back(static_cast<u8>((nlen >> 8) & 0xFF));
        zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
                    raw.begin() + static_cast<std::ptrdiff_t>(offset + chunk));
        offset += chunk;
    } while (offset < raw.size());
    append_be32(zlib, adler32_update(1, raw.data(), raw.size()));

    std::vector<u8> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<u8> ihdr;
    append_be32(ihdr, static_cast<u32>(width));
    append_be32(ihdr, static_cast<u32>(height));
    ihdr.push_back(8);  // bit depth
    ihdr.push_back(2);  // colour type: RGB
    ihdr.push_back(0);  // compression
    ihdr.push_back(0);  // filter
    ihdr.push_back(0);  // interlace
    append_chunk(png, "IHDR", ihdr);
    append_chunk(png, "IDAT", zlib);
    append_chunk(png, "IEND", {});

    if (!fs::ensure_parent_directory(path, error)) return false;
    return fs::write_binary_file(path, png, error);
}

// ---------------------------------------------------------------------------
// Saves
// ---------------------------------------------------------------------------
std::string saves_directory(const std::string& data_dir) { return fs::resolve_path(data_dir, "saves"); }

std::string format_local_time(std::filesystem::file_time_type time) {
    // Portable file_clock -> system_clock conversion (libstdc++ lacks
    // file_clock::to_sys before GCC 14).
    const auto system_time = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        time - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
    const std::time_t seconds = std::chrono::system_clock::to_time_t(system_time);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &seconds) != 0) return {};
#else
    if (localtime_r(&seconds, &local) == nullptr) return {};
#endif
    char buffer[32];
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &local) == 0) return {};
    return buffer;
}

std::vector<SaveFile> list_saves(const std::string& data_dir, std::string* error) {
    std::vector<SaveFile> saves;
    const std::string dir = saves_directory(data_dir);
    if (!fs::is_directory(dir)) return saves;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(fs::path_from_utf8(dir), ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        SaveFile file;
        file.name = fs::utf8_from_path(entry.path().filename());
        if (file.name.empty() || file.name[0] == '.') continue;
        file.size = static_cast<u64>(entry.file_size(ec));
        if (ec) file.size = 0;
        file.modified = format_local_time(entry.last_write_time(ec));
        saves.push_back(std::move(file));
    }
    if (ec && error != nullptr) *error = ec.message();
    std::sort(saves.begin(), saves.end(), [](const SaveFile& a, const SaveFile& b) { return a.name < b.name; });
    return saves;
}

bool has_any_save(const std::string& data_dir) {
    for (const SaveFile& save : list_saves(data_dir)) {
        if (save.size > 0) return true;
    }
    return false;
}

std::string format_byte_size(u64 bytes, const std::string& locale) {
    char buffer[64];
    if (bytes < 1024) {
        std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
        return buffer;
    }
    const char* decimal = locale == "pt-BR" ? "," : ".";
    double value = static_cast<double>(bytes) / 1024.0;
    const char* unit = "KB";
    if (value >= 1024.0) {
        value /= 1024.0;
        unit = "MB";
    }
    std::snprintf(buffer, sizeof(buffer), "%.1f", value);
    std::string text = buffer;
    if (std::string(decimal) != ".") {
        const std::size_t dot = text.find('.');
        if (dot != std::string::npos) text[dot] = decimal[0];
    }
    return text + " " + unit;
}

// ---------------------------------------------------------------------------
// Control reference rows
// ---------------------------------------------------------------------------
namespace {

const BindingRow kLauncherBindings[] = {
    {"controls.move", "key.arrows4", "pad.dpad"},
    {"controls.confirm", "key.enter_space", "pad.a"},
    {"controls.back", "key.esc_back", "pad.b"},
};

// The game rows mirror docs/m3-linux.md and the SDL3 platform defaults.
const BindingRow kGameBindings[] = {
    {"controls.game.move", "key.arrows", "pad.dpad"},
    {"controls.game.menu", "key.enter", "pad.start"},
    {"controls.game.abc", "key.zxc", "pad.abc"},
    {"controls.game.xyz", "key.asd", "pad.xyz"},
    {"controls.game.lr", "key.qe", "pad.lr"},
    {"controls.game.quit", "key.esc", "pad.guide"},
};

}  // namespace

std::span<const BindingRow> launcher_bindings() { return kLauncherBindings; }
std::span<const BindingRow> game_bindings() { return kGameBindings; }

// ---------------------------------------------------------------------------
// Gamepad binding names and shipped string-table status
// ---------------------------------------------------------------------------
std::string gamepad_binding_label(int code, const std::string& locale) {
    switch (code) {
        case -2: return "RT";
        case -1: return "LT";
        case 0: return "A";
        case 1: return "B";
        case 2: return "X";
        case 3: return "Y";
        case 4: return "Back";
        case 5: return "Guide";
        case 6: return "Start";
        case 7: return "L3";
        case 8: return "R3";
        case 9: return "LB";
        case 10: return "RB";
        case 11: return "D-pad ↑";
        case 12: return "D-pad ↓";
        case 13: return "D-pad ←";
        case 14: return "D-pad →";
        case 15: return "Misc 1";
        case 16: return "Paddle R1";
        case 17: return "Paddle L1";
        case 18: return "Paddle R2";
        case 19: return "Paddle L2";
        case 20: return "Touchpad";
        case 21: return "Misc 2";
        case 22: return "Misc 3";
        case 23: return "Misc 4";
        case 24: return "Misc 5";
        case 25: return "Misc 6";
        default: break;
    }
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), tr(locale, "pad.button"), code);
    return buffer;
}

int StringTableStatus::approved_percent() const {
    if (total <= 0) return 0;
    return (approved * 100 + total / 2) / total;
}

StringTableStatus inspect_string_table(const std::string& path) {
    StringTableStatus status;
    std::string text;
    if (!fs::read_text_file(path, text)) return status;
    i18n::Json root;
    if (!i18n::parse_json(text, root) || !root.is_object()) return status;
    const i18n::Json* entries = root.find("entries");
    if (entries == nullptr || !entries->is_array()) return status;
    status.found = true;
    status.path = path;
    for (const i18n::Json& entry : entries->items()) {
        if (!entry.is_object()) continue;
        ++status.total;
        const i18n::Json* state = entry.find("status");
        if (state != nullptr && state->is_string() && state->as_string() == "approved") ++status.approved;
        const i18n::Json* target = entry.find("target_pt_br");
        if (target != nullptr && target->is_string() && !target->as_string().empty()) ++status.translated;
    }
    return status;
}

StringTableStatus find_string_table(const std::vector<std::string>& dirs, const std::string& locale) {
    if (locale.empty()) return {};
    for (const std::string& dir : dirs) {
        if (dir.empty()) continue;
        const std::string path = fs::resolve_path(dir, "strings/" + locale + ".json");
        if (!fs::is_regular_file(path)) continue;
        StringTableStatus status = inspect_string_table(path);
        if (status.found) return status;
    }
    return {};
}

}  // namespace wach::app::launcher
