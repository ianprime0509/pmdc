// The VEDSE messages, as they appear in the original.
//
// The messages are printed by DOS INT 21h,9, which stops at a "$" rather than
// at a NUL, so every message here ends with a "$" as in the original. A NUL is
// ordinary text to the print path: the fixed-width vname field carries NUL
// padding when a voice name is shorter than 7 characters, and the padding has
// to reach the console to blank the tail of a previously displayed name.
//
// Unlike the MC and PMD translations, the messages printed to standard output
// keep the original's CRLF line endings: the editor runs the terminal in raw
// mode, where a lone LF does not return the carriage.
//
// The escape sequences in them are the PC-98 console's, and are translated for
// a terminal emulator on the way out by vedse_stdio.

// :1489
#define escp "\033"

// :1491
// mes_1, mes_2a, and mes_2b are written to the .MML file, so they keep their
// original CRLF line endings and their NUL terminators: they are copied by
// mes_set, which stops at a NUL, and are never printed.
static const char mes_1[] = "; nm alg fbl\r\n";
// :1492
static const char mes_2a[] = "; ar  dr  sr  rr  sl  tl  ks  ml  dt ams   seg";
// :1493
static const char mes_2b[] = "; ar  dr  sr  rr  sl  tl  ks  ml  dt ams";
// :1494
static const char mes_start[] = escp "[01;74H処理中$";
// :1495
static const char mes_fin[] = escp "[01;74H      $";

// :1497
static const char title_mes[] =
    "Voice Editor for PMD .FF file with SSG-EG ver.1.9a\r\n"
    "      Programmed by M.Kajihara 2020.03.07\r\n"
    "\r\n$";

// :1501
static const char usage_mes[] = "Usage: vedse filename[.FF]\r\n$";

// :1503
static const char disk_errmes[] = "ファイルのアクセスに失敗しました。\r\n$";

// :1505
static const char complete_mes[] = escp "*saveして終了しました。\r\n$";
// :1506
static const char exit_mes[] = escp "*saveせず終了しました。\r\n$";

// :1508
static const char screen[] =
    escp "*[[[ PMD Voice Editor ver.1.9a ]]] / Programmed by M.Kajihara 2020.03.07\r\n"
    escp "[03;00H=================== Edit Area ==================="
    escp "[25;00H================================================="
    escp "[14;00H=================== Push Area ==================="
    escp "[05;00H$";

// :1515
static const char base[] =
    "      NUM ALG FBL\r\n"
    "      000 000 000\r\n"
    "       AR  DR  SR  RR  SL  TL  KS  ML  DT AMS SEG\r\n"
    "slot1 000 000 000 000 000 000 000 000 000 000 000\r\n"
    "slot2 000 000 000 000 000 000 000 000 000 000 000\r\n"
    "slot3 000 000 000 000 000 000 000 000 000 000 000\r\n"
    "slot4 000 000 000 000 000 000 000 000 000 000 000\r\n$";

// :1524
static const char notice[] =
    escp "[03;52H====== Key Instruction ======"
    escp "[04;52H--------- PLAY系統 ----------"
    escp "[05;52Hフルキー下２段   鍵盤(cがド) "
    escp "[06;52HINS/DEL          Octave +1/-1"
    escp "[07;52H--------- EDIT系統 ----------"
    escp "[08;52H↑↓←→         カーソル移動"
    escp "[09;52H数字又は改行     数値 入力   "
    escp "[10;52HROLLUP/ROLLDOWN  数値 +1/-1  "
    escp "[11;52Hf･1              ↓Push      "
    escp "[12;52Hf･2              ↑↓Exchange"
    escp "[13;52Hf･3              ↑Pop       "
    escp "[14;52Hf･4              変更前に戻す"
    escp "[15;52Hf･6              音色名の変更"
    escp "[16;52H------ MML書き出し系統 ------"
    escp "[17;52Hf･7              一個(SEG有) "
    escp "[18;52Hf･8              一個(SEG無) "
    escp "[19;52Hf･9              全部(SEG有) "
    escp "[20;52Hf･10             全部(SEG無) "
    escp "[21;52H---------- その他 -----------"
    escp "[22;52HHELP             KEY／ALG切替"
    escp "[23;52HESC              saveして終了"
    escp "[24;52HQ                saveせず終了"
    escp "[25;52H============================="
    escp "[16;00H$";

// :1550
static const char notice2[] =
    escp "[03;52H======== Algorhythm ========="
    escp "[04;52H      ┏┓                     "
    escp "[05;52H ALG0:┗1━━━2━━━3━━━4→       "
    escp "[06;52H      ┏┓                     "
    escp "[07;52H ALG1:┗1━┳━3━━━4→           "
    escp "[08;52H       2━┛                   "
    escp "[09;52H      ┏┓                     "
    escp "[10;52H ALG2:┗1━━━━━┳━4→           "
    escp "[11;52H       2━━━3━┛               "
    escp "[12;52H      ┏┓                     "
    escp "[13;52H ALG3:┗1━━━2━┳━4→           "
    escp "[14;52H           3━┛               "
    escp "[15;52H      ┏┓                     "
    escp "[16;52H ALG4:┗1━━━2→               "
    escp "[17;52H       3━━━4→               "
    escp "[18;52H      ┏┓ ┏━2→               "
    escp "[19;52H ALG5:┗1━╋━3→               "
    escp "[20;52H         ┗━4→       ┏┓      "
    escp "[21;52H      ┏┓        ALG7:┗1→    "
    escp "[22;52H ALG6:┗1━━━2→        2→    "
    escp "[23;52H           3→        3→    "
    escp "[24;52H           4→        4→    "
    escp "[25;52H============================="
    escp "[16;00H$";

// :1576
// The original prints keypush_mes and keypush_dat in one DOS call, because
// keypush_mes has no terminator of its own; here each carries its own "$" and
// the two are printed separately. keypush_dat is mutable and lives in struct
// vedse: ' ', ' ', '$', the original's keypush_dat db "  $".
static const char keypush_mes[] = escp "[06;02H$";
// :1577
static const char default_keypush_dat[] = {' ', ' ', '$'};
// :1578
static const char keydata[] = "A-A B-B C D-D E-E F G-G A-A B-B C D-D E-";

// :1580
static const char octarb_mes[] = escp "[05;38HOctave : $";
// :1581
// As with keypush_mes, the original prints vname_mes together with vname in one
// DOS call; here each carries its own "$" and they are printed separately.
static const char vname_mes[] = escp "[05;21HName : $";
// :1582
// ' ', seven times, '$': the original's vname db "       $". The seven bytes
// are the whole name field, printed as-is so that a short name's NUL padding
// blanks the rest of the previous name.
static const char default_vname[] = {' ', ' ', ' ', ' ', ' ', ' ', ' ', '$'};
// :1583
// The original's nothing db "???????" has no terminator; it is only ever copied
// with a length of 7.
static const char nothing[] = "???????";
// :1584
static const char vname_cursor[] = escp "[05;28H$";
// :1585
static const char normal[] = escp "[37m$";
// :1586
static const char reverse[] = escp "[47m$";
// :1587
static const char cls[] = escp "[>1h" escp "[>5h" escp "*$";
// :1588
static const char crt_return[] = escp "[>1l" escp "[>5l$";
// :1589
static const char cursor_on[] = escp "[>5l$";
// :1590
static const char cursor_off[] = escp "[>5h$";
// :1591
static const char cursor_down[] = escp "[11B$";
// :1592
static const char space[] = "   $";
