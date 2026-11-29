#include "lessons.h"

// The counting chapter changes one piece of text again and again, and the scene
// that holds it is five lines the editor has no room for once the frame
// function is there. It is given already made, run before the learner's lines
// and never shown, so the lines they see are only the ones they change. The
// drawing is apps/hello/main.js's, cut down to one piece of text.
static const char PRELUDE_T[] =
    "let t\n"
    "kobako.kasane.replace(tx => {\n"
    "  tx.background(0x2050a0ff)\n"
    "  t = tx.text({bounds: [40, 60, 240, 78], color: 0xffffffff,\n"
    "    text: 'COUNT 0', capacity: 32})\n"
    "})\n";

static const lesson_t LESSONS[] = {
{
    .title="1行で hello を出す",
    .body={"Enter でエディタを開こう。",
           "print('hello') と入力し、",
           "Ctrl+R を押して実行する。",
           "コンソールに hello が",
           "出れば成功。' ' は文字列。"},
    .hint="赤い字が出たら、綴りと括弧を確認。",
    .code="print('hello')\n",
    .preload=false, .prelude=NULL,
    .check=CHECK_PRINTS, .want="hello",
},
{
    .title="エラーから綴りを直す",
    .body={"まず prnt('hello') を実行。",
           "コンソールの赤い字から",
           "prnt を見つけよう。",
           "print に直してもう一度実行。",
           "hello が出れば修正できた。"},
    .hint="is not defined は「その名前は未定義」。",
    .code="prnt('hello')\n",
    .preload=false, .prelude=NULL,
    .check=CHECK_ERROR_THEN_PRINTS, .want="is not defined", .want2="hello",
},
{
    .title="式と文字列を比べる",
    .body={"print(1 + 2) で式を計算。",
           "print('1 + 2') は文字列。",
           "2行を実行して違いを確認。",
           "コンソールには順に",
           "3 と 1 + 2 が表示される。"},
    .hint="数字や + を変えて、結果を予想しよう。",
    .code="print(1 + 2)\nprint('1 + 2')\n",
    .preload=false, .prelude=NULL,
    .check=CHECK_PRINTS, .want="3",
},
{
    .title="変数で同じ値を使う",
    .body={"let a = 5 で値に名前を付ける。",
           "a * 2 は2倍、a + 1 は1足す。",
           "同じ a を2つの式で使って、",
           "コンソールに 10 と 6 を出す。",
           "次は a の値だけ変えてみよう。"},
    .hint="2つの結果が一緒に変わることを確かめよう。",
    .code="let a = 5\nprint(a * 2)\nprint(a + 1)\n",
    .preload=false, .prelude=NULL,
    .check=CHECK_PRINTS_BOTH, .want="10", .want2="6",
},
{
    .title="背景色を変える",
    .body={"replace で画面を組み立てる。",
           "background の黒を青に変更。",
           "0x000000ff → 0x2050a0ff",
           "実行して内蔵LCDの色を確認。",
           "Esc で実行を終えて戻る。"},
    .hint="色は RGB と不透明度。末尾の ff は不透明。",
    .code="kobako.kasane.replace(tx => {\n"
          "  tx.background(0x000000ff)\n"
          "})\n"
          "globalThis.frame = () => {}\n",
    .preload=true, .prelude=NULL,
    .check=CHECK_CHANGED, .want="0x000000ff",
},
{
    .title="画面に好きな文字を置く",
    .body={"tx.text で画面に文字を置く。",
           "text は内容、color は色。",
           "まず実行して HELLO を確認。",
           "Esc で戻り、HELLO を好きな",
           "英字に変えてもう一度実行。"},
    .hint="bounds は文字の範囲。次の章で動かそう。",
    .code="kobako.kasane.replace(tx => {\n"
          "  tx.background(0x2050a0ff)\n"
          "  tx.text({bounds: [40, 60, 240, 78],\n"
          "    color: 0xffffffff, text: 'HELLO'})\n"
          "})\n"
          "globalThis.frame = () => {}\n",
    .preload=true, .prelude=NULL,
    .check=CHECK_CHANGED, .want="'HELLO'",
},
{
    .title="文字を右下に動かす",
    .body={"bounds は [左, 上, 右, 下]。",
           "内蔵LCDは横240、縦135。",
           "color を 0xff4040ff にする。",
           "次に右下へ置いて見比べる。",
           "例 [120, 95, 240, 130]"},
    .hint="左上が (0, 0)。下に行くほど y が増える。",
    .code="kobako.kasane.replace(tx => {\n"
          "  tx.background(0x2050a0ff)\n"
          "  tx.text({bounds: [40, 60, 240, 78],\n"
          "    color: 0xffffffff, text: 'HELLO'})\n"
          "})\n"
          "globalThis.frame = () => {}\n",
    .preload=true, .prelude=NULL,
    .check=CHECK_CHANGED, .want="0xffffffff",
},
{
    .title="Enter でカウンターを進める",
    .body={"frame は実行中に呼ばれる。",
           "b & 0x4000 で Enter を調べる。",
           "押すたびに n を1増やして、",
           "patch で t の文字を更新。",
           "実行中に Enter を押そう。"},
    .hint="COUNT が増えたら Esc。t は用意してある。",
    .code="let n = 0\n"
          "globalThis.frame = (b) => {\n"
          "  if (!(b & 0x4000)) return\n"
          "  n += 1\n"
          "  kobako.kasane.patch(tx =>\n"
          "    t.setText(tx, 'COUNT ' + n))\n"
          "  print('ENTER ' + n)\n"
          "}\n",
    .preload=true, .prelude=PRELUDE_T,
    .check=CHECK_PRINTS_PREFIX, .want="ENTER ",
},
{
    .title="日本語のメッセージを書く",
    .body={"font: 'body' で日本語を表示。",
           "まず実行して挨拶を確認。",
           "編集中は Ctrl+J でかな入力。",
           "文字列を名前や好きな言葉に",
           "変えて、もう一度実行しよう。"},
    .hint="入力を英字に戻すにはもう一度 Ctrl+J。",
    .code="kobako.kasane.replace(tx => {\n"
          "  tx.background(0x2050a0ff)\n"
          "  tx.text({bounds: [40, 60, 240, 78],\n"
          "    font: 'body', color: 0xffffffff,\n"
          "    text: 'こんにちは'})\n"
          "})\n"
          "globalThis.frame = () => {}\n",
    .preload=true, .prelude=NULL,
    .check=CHECK_JAPANESE, .want="'body'",
},
};

#define LESSON_N (sizeof(LESSONS)/sizeof(LESSONS[0]))

unsigned lesson_count(void) { return LESSON_N; }

const lesson_t *lesson_at(unsigned index) {
    return index<LESSON_N ? &LESSONS[index] : &LESSONS[0];
}

// The calls and numbers stay opaque however carefully a chapter explains them,
// so they are also gathered where Tab can reach them from any chapter.
static const char *const REFERENCE[LESSON_REF_ROWS] = {
    "Enter で編集、Ctrl+R で実行",
    "print() はコンソールに出す",
    "replace は画面を組み立てる",
    "patch は一部を更新する",
    "bounds は [左, 上, 右, 下]",
    "色は 0xRRGGBBAA",
    "実行を終えるには Esc",
};

const char *lesson_reference(unsigned row) {
    return row<LESSON_REF_ROWS ? REFERENCE[row] : "";
}
