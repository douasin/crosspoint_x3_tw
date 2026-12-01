# CrossPoint X3 繁中版

給 Xteink X3 用的繁體中文閱讀器韌體，以開源的 [CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader) 為基礎修改。

**不用再插拔記憶卡。** 書、桌布、設定都在電腦或手機的瀏覽器上處理好，X3 只要按一下同步。

上游原有的功能（EPUB 閱讀、書籤、摘錄、字典、SD 卡字型、無線傳檔等）都還在；這個版本多做的是下面這幾樣，全部針對「在 X3 上讀繁體中文書」。

免費、開源，和 Xteink 以及任何裝置廠商都沒有關係。

## 這個版本多了什麼

### 在電腦或手機上管理，X3 一鍵同步

X3 的螢幕小、按鍵少，不適合拿來整理東西。這個版本把整理的事搬到 [書庫 server](https://github.com/douasin/x3_tw_server) 的網頁上，在你順手的電腦或手機上做：

- **放書**：把 EPUB 或 TXT 拖進網頁就好。TXT 會自動切章、做成 EPUB。
- **換桌布**：上傳任何圖片，自動轉成 X3 的格式；時段、固定圖、疊圖的效果都在網頁上排好、預覽好。
- **接著讀**：同一本書在手機瀏覽器上也能讀，讀到哪裡和 X3 互通。
- **看統計**：X3 的翻頁記錄交上去，算成每天、每個時段、每本書各讀了多久。
- **設發票載具條碼**：填一次，之後在 X3 上按一下就顯示。

全部弄好之後，在 X3 上進「檔案傳輸 → 書庫更新器」按一下：新的書抓下來、不要的書刪掉、桌布與配置換好、閱讀位置兩邊對齊。不用拔卡，不用接線，不用在小螢幕上一個一個選。

![書庫 server 的管理頁：把書拖進來，確認後 X3 同步就有](https://raw.githubusercontent.com/douasin/x3_tw_server/main/docs/screenshots/books.png)

server 在自己的電腦上執行一個指令就能用，不用租主機也不用部署，見 [x3_tw_server](https://github.com/douasin/x3_tw_server)。不架 server 也可以：下面每一項都能單獨用，只是檔案要自己放進 SD 卡，見「不用 server 的功能：檔案怎麼放」。

### 閱讀統計與熱度圖

X3 在每次翻到新的一頁時記下時間，首頁選單的「閱讀統計」把它整理成：

- 今天、本週、本月、累計各讀了多久，以及連續閱讀幾天
- 近幾週的熱度圖：一天一格，讀得越久顏色越深
- 一週裡的閱讀時段：星期幾的幾點最常在讀
- 讀最多的書

兩次翻頁之間停了 3 分鐘以內算在讀，超過的部分不算；一天從凌晨 4 點開始，所以半夜讀到一兩點仍然算在前一天。

不需要 server。只要 X3 的時鐘對過時（連一次 Wi-Fi 就會對時），之後離線也照常記錄。

### 桌布管理

休眠畫面不只是放一張圖。在「設定 → 顯示 → 桌布」裡可以：

- 輪播：多張圖每次休眠換一張
- 時段：最多六個時段，各自指定星期幾、幾點到幾點，各放各的圖。例如上班時間顯示工牌，晚上顯示喜歡的圖
- 固定顯示：指定某一張每次都顯示
- 決定時段和固定圖誰優先
- 疊在目前畫面上：休眠時保留正在讀的那一頁，把桌布疊上去；可以選白、淺灰、深灰哪幾種深淺要透明
- 閱讀中休眠改用書的封面
- 在 X3 上直接瀏覽每一張圖、搬到別的用途、刪除，並預覽疊圖的效果

### 直書

字由上到下、行由右到左，往左是下一頁。中文字、注音、全形標點保持直立，括號與破折號自動轉成直排的樣子，插圖維持正的。

在「設定」的閱讀清單，或閱讀中按確認鍵叫出的閱讀選單裡切換，同一本書隨時可以換，閱讀位置不會跑掉。選字、摘錄、查字典在直書下一樣能用。

### 缺字補充字型

SD 卡上的閱讀字型為了省空間，只收常用的字。書裡出現字型沒有的字（圈號數字、特殊符號、罕用漢字）時，原本會顯示成方框。

這個版本可以在主字型旁邊放一個很小的「補充檔」，主字型沒有的字就到補充檔裡找，不用重做整套字型。

### 發票載具條碼

結帳時不用掏手機：把電源鍵的短按設成「手機條碼」，按一下，X3 就全螢幕顯示你的電子發票手機條碼，給店家的掃描器掃；再按任何一個鍵回到原本的畫面。在書裡、在首頁都叫得出來。

條碼的內容在書庫 server 的管理頁設定，同步時帶到 X3；X3 收到之後，電源鍵短按的選項裡才會出現這一項。所以這個功能需要搭配 server，見下面「搭配自己的 server」。

### 繁體中文介面

選單與說明都有繁體中文。

## 刷機前請先看

- **只能刷在 Xteink X3。** 韌體檔名裡的 `x3-x4` 是沿用上游的命名，這個版本只為 X3 編譯，不要刷在 X4 或其它機型。
- **USB 被鎖的機器不要刷。** 部分從第三方賣場買到的 Xteink 出廠時鎖了 USB 刷機，上游的解鎖工具只支援 CrossPoint 與 CrossInk 兩種韌體。在被鎖的機器上刷其它韌體（包含這一版）可能讓機器永久無法再刷回去。細節見上游的 [README](https://github.com/crosspoint-reader/crosspoint-reader#usb-locked-devices-xteink-unlocker)。

## 安裝

1. 到 [Releases](https://github.com/douasin/crosspoint_x3_tw/releases/latest) 下載 `crosspoint-<版本>-x3-x4.bin`。
2. 用 USB-C 把 X3 接上電腦，喚醒機器。
3. 打開 https://crosspointreader.com/#flash-tools ，選 X3，點「Custom .bin」，上傳剛才下載的檔。

之後有新版時，在 X3 的設定裡檢查更新就會從這個倉下載，不用再接電腦。

要換回官方韌體或上游的 CrossPoint，同一個網頁就可以刷。

閱讀字型不含在韌體裡，要另外放到 SD 卡，見下面「閱讀字型與補充字型」。

## 不用 server 的功能：檔案怎麼放

以下都是把 SD 卡接到電腦，或用 X3 的「檔案傳輸」從瀏覽器上傳。

### 桌布

圖放在哪個資料夾，就代表它用在哪裡：

```
/sleep            一般輪播
/sleep_slot_1     第 1 個時段的圖
/sleep_slot_2     第 2 個時段的圖
…
/sleep_slot_6     第 6 個時段的圖
/sleep_off        留在卡上但不使用
```

- 圖檔格式：528×792、四階灰（2-bit、調色盤 0／85／170／255）、不壓縮的 BMP。這個格式韌體不用轉換，直接顯示。
- 時段的星期與時間在 X3 上設定：「設定 → 顯示 → 桌布 → 時段」。時段要生效，X3 的時鐘要對過時。
- 固定顯示、把圖搬到別的用途、刪除，都可以在「設定 → 顯示 → 桌布 → 圖片清單」裡做，不用回電腦搬檔案。
- 設了固定圖、又讓固定圖優先時，時段不會生效。要讓時段先看，打開「時段優先於固定圖」。

### 閱讀字型與補充字型

[Releases](https://github.com/douasin/crosspoint_x3_tw/releases) 裡提供八套處理好的繁體中文字型，每套一個壓縮檔，裡面是六個字級的主字型、對應的補充檔與字型的授權：

| 壓縮檔 | 字型 |
|---|---|
| `LXGWWenKaiTC` | 霞鶩文楷 TC |
| `NotoSerifTC` | 思源宋體 |
| `NotoSansTC` | 思源黑體 |
| `GenWanMinTW` | 源雲明體 |
| `GenYoMinTW` | 源樣明體 |
| `Huninn` | 粉圓 |
| `SweiB2Sugar` | 獅尾 B2 加糖宋體 |
| `TaipeiSansTC` | 台北黑體 |

下載想用的那幾套，解開後把整個資料夾放到 SD 卡的 `/fonts/` 底下：

```
/fonts/<字型名稱>/<字型名稱>_<字級>.cpfont          主字型
/fonts/<字型名稱>/<字型名稱>_<字級>-sup.cpfont      這個字級的補充檔
```

例如 `/fonts/LXGWWenKaiTC/LXGWWenKaiTC_14.cpfont` 與同資料夾的 `LXGWWenKaiTC_14-sup.cpfont`。

- 放好之後在 X3 的文字設定裡選字型。一套約 12 到 54 MB，不用全部都放。
- 補充檔會跟著主字型自動載入，不用另外選。
- 要用別的字型，主字型的做法和上游相同，見 [SD 卡字型說明](./docs/sd-card-fonts.md)。

### 閱讀統計

不用放任何檔案。記錄與統計存在 SD 卡的 `/.crosspoint/` 底下：

```
/.crosspoint/reading_log.txt             還沒整理的翻頁記錄
/.crosspoint/reading_time_summary.txt    整理好的統計
```

進「閱讀統計」時，X3 會把記錄整理進統計並清掉記錄。每天的數字保留最近 182 天，更早的只算在累計裡。刪掉這兩個檔就是把統計歸零。

### 直書

不用放任何檔案，在設定或閱讀選單裡切換。

## 搭配自己的 server（選用）

在 SD 卡根目錄放一個 `library_sync.json`：

```json
{
  "url": "https://你的伺服器/裝置入口/",
  "directUrl": "http://區域網路裡的位址/裝置入口/"
}
```

`directUrl` 可以不寫；有寫的話 X3 會先試它，連不上再用 `url`。X3 下次進「檔案傳輸 → 書庫更新器」時會把設定收進去，並刪掉這個檔。

現成的 server 在 [x3_tw_server](https://github.com/douasin/x3_tw_server)：在自己的電腦上一個指令就能跑，把 EPUB 或 TXT 拖進網頁就能匯入，啟動時會直接印出上面這個檔要寫的內容。

想自己寫 server 也可以。介面是純文字、一行一筆，完整定義寫在 [`src/sync/LibrarySync.h`](./src/sync/LibrarySync.h) 開頭的註解裡。

有設 server 之後，閱讀時間改由 server 計算並彙整（可以和其它裝置的閱讀時間合在一起），X3 不再自己整理。

## 自己編譯

需要 [pioarduino PlatformIO Core](https://github.com/pioarduino/platformio-core) 與 Python 3.8 以上。

```bash
git clone --recursive https://github.com/douasin/crosspoint_x3_tw
cd crosspoint_x3_tw

# 如果 clone 時沒有加 --recursive：
git submodule update --init --recursive

pio run -e default
```

編好的檔案在 `.pio/build/default/firmware.bin`。

## 和上游的其它差異

- 「檔案傳輸」選單裡不列出 Calibre 無線連線與 OPDS 瀏覽器（程式仍在，只是不顯示）。
- 休眠畫面相關的設定集中到「設定 → 顯示 → 桌布」這一頁。
- 沒有「根目錄放一張 sleep.bmp 就固定顯示」這個做法，改成在圖片清單裡指定固定顯示的圖，圖留在原來的資料夾、檔名不變。

上游的使用說明仍然適用於沒有改到的部分：[使用手冊](./USER_GUIDE.md)、[字典](./docs/dictionary.md)、[無線傳檔](./docs/webserver.md)。這些文件是上游的英文原文。

## 授權與來源

MIT 授權，見 [LICENSE](./LICENSE)。

這個版本的基礎是 [CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader)，由它的社群開發與維護；提交歷史裡保留了每一位上游作者的署名。這個倉是獨立維護的修改版，不是上游的官方版本，問題請不要回報給上游。
