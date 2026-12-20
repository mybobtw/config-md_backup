# 變更記錄

## 變更：關於頁加入 Bob.tw 標誌
- 新增資源 `res\bobtw-logo.png`（RGBA 透明背景，206x256）嵌入為 RCDATA 3，顯示於「關於」頁右下角（153x190，靠右下對齊，位置 x=727、y=396，不遮住狀態列）。載入時以 GDI+ 縮放並合成到 `COLOR_BTNFACE` 底色，與視窗底色一致；HBITMAP 於程式結束時釋放。
- 原 `LoadLogo` 泛化為 `LoadPngRes(resId, w, h)`，RCDATA 2 的 128x128 標誌沿用。
- 「關於」頁內容整體上移 60 px（區塊起點 y=150 改為 y=90，安全提醒 y=370 改為 y=310），相對版面不變。
- 新增 `tools\make-bobtw-logo.py`：由 `D:\AI-Prj\Bob.tw-logo.webp` 產生 `res\bobtw-logo.png`（需 Pillow：`pip install pillow`；僅在要重新產生圖檔時需要，建置不需要）。

## 變更：設定改以 XML 儲存
- 設定檔由 `config-md_backup.ini` 改為 `config-md_backup.xml`（UTF-8、XmlLite；新增 `src\settings.h/.cpp`，連結 `xmllite.lib`，`xmllite.dll` 為 Windows 內建）。涵蓋備份目的地、格式、保留份數、群組、排除資料夾、專案清單與排程（含上次執行時間）。
- 強化：禁止 DTD、1 MB 上限、忽略未知項目、數值夾限、格式錯誤時用預設值並保留 `.xml.bad`；原子寫入（.tmp → MoveFileEx）。
- 遷移：偵測到舊 ini 且無 xml 時匯入一次，並將 ini 更名為 `.ini.migrated`；程式不再寫入任何 ini（所有存檔點皆經 `SaveCfg` → `SaveSettings`）。
- 測試新增 S1–S7；`--smoke` 加入設定往返並確認無 `.ini`。`.gitignore` 加入 `config-md_backup.xml`、`*.xml.bad`、`*.ini.migrated`。

## 變更：檢查環境移入日誌頁並改為表格
- 「檢查環境」由「關於」頁移到「日誌」頁：頁面上方新增報表式表格（狀態／檢查項目／結果／修正指令），狀態依 ✔／ℹ／⚠／✘ 著色；日誌文字方塊移到表格下方。
- 新增按鈕「檢查環境」（青）重新整理表格、「複製結果」（橘）複製全部列（Tab 分隔，亦支援 Ctrl+C）；選取列時完整修正指令顯示於狀態列。
- 「關於」頁移除檢查環境按鈕與結果方塊，內容重新置中。啟動提示改為「請至日誌頁查看」。

## 變更：7z 輸出、還原改為更名原檔、群組配色
- 輸出格式改為「資料夾／7z 壓縮檔」（預設 7z，副檔名 .7z）；Backup 不再建立 ZIP。呼叫外部 7-Zip 的 `7z.exe`（新增外部相依）：先暫存為 `.partial` 資料夾，再 `7z a -t7z -mx=5 -y` 壓縮成 `.7z.partial`，結束碼 0 才改名，暫存一律刪除。新增 `DetectSevenZip`（登錄 → ProgramFiles → PATH，可注入 hooks）、環境檢查項目「7-Zip（7z.exe）」（問題時附 `winget install --id 7zip.7zip -e`）。7z 不存在時備份以日誌清楚報錯，資料夾格式不受影響。
- 還原 .7z：`7z x -y -snl- -o<暫存>` 解壓縮到唯一暫存資料夾後走資料夾還原流程，結束或 `DiscardPlan` 時刪除；舊版 .zip 仍可還原（保留 `ZipReader`，`ZipWriter` 僅供測試）。`ListBackups`／`PruneOld` 支援 .7z 與舊版 .zip。
- ini：新增 `format=7z|folder`，舊版 `zip=1/0`、`format=zip` 視為 7z／資料夾。
- 還原遇到同名既有檔案：不再覆蓋、不再建立還原前快照（移除 `cfgbak_prerestore_` 機制）；改把原檔更名為 `<名稱>.bak_YYYYMMDD_HHMMSS`（重名加 `_1`…，保留原 mtime／屬性）再寫入；更名失敗＝該檔失敗且不寫入；寫入失敗會嘗試改回原名。日誌「已將原檔更名為 …」。`.bak_*` 不會自動刪除，且不納入之後的備份。`ExecuteRestore` 簽章移除 `snapDir`。
- 備份頁偵測清單依群組著色（`NM_CUSTOMDRAW`，常數 `kGroupText`／`kGroupBack`）。
- 測試：新增 U9、I16，改寫 I2／I4／I5，其餘改用資料夾格式或舊版 zip；7z 往返在找不到 7z.exe 時 SKIP。`--smoke` 只在找得到 7z.exe 時測 7z，否則輸出 `smoke: 7z skipped`，仍測資料夾格式。

## 修正：環境檢查文字與顯示
- 「已安裝程式：X：未偵測到（…）」語意矛盾，改為「程式偵測：X」，結果為「已安裝（證據）」或「未安裝（已檢查：路徑／PATH／登錄，皆未找到）」；「仍可手動勾選備份」改為清單末端單一註記。
- `DetectInstalled` 的 `Installed` 新增 `checked`（已檢查位置清單）；測試 U8 新增對應檢查。
- 狀態標記改為「✔ 正常／ℹ 資訊／⚠ 警告／✘ 問題」，不再同時出現符號與英文 OK。
- 「關於」頁清單改從最上方顯示，並上移、加高，以完整顯示全部項目。

## 改進：環境檢查改為程式內顯示
- 環境檢查結果不再使用訊息視窗：「關於」頁「檢查環境」按鈕下方新增唯讀清單（列出全部項目與狀態，警告／問題附修正指令，可複製）；按鈕與啟動時皆更新清單。
- 啟動時有警告／問題只寫日誌、顯示系統匣氣泡與狀態列提示，不跳視窗。

## 改進：環境檢查列出全部項目
- 「重新檢查環境」按鈕改名為「檢查環境」。
- `CheckEnv` 改為回傳所有項目（OS 版本、使用者資料夾、備份位置可寫入、受控資料夾存取、磁碟剩餘空間、是否在 OneDrive、程式資料夾可寫入、Claude／Antigravity／Gemini CLI／VS Code 安裝偵測）及各自狀態（OK／資訊／警告／問題）。啟動時完整清單寫入日誌。未偵測到程式為資訊，不算問題。

## 強化：還原連結防護
- 還原目標路徑（基底以下的各層目錄與目標檔案）若為符號連結或交接點（reparse point）則拒絕：`PlanRestore` 列入 rejected，`WriteTarget` 於寫入時再檢查，快照步驟不跟入。基底本身仍允許為 junction。
- 新增測試 I15（junction 指向外部目錄，無法建立時 SKIP）。
- `main.cpp` 群組核取方塊改用 `kGroupCount`；移除 `engine.cpp` 中多餘的 C6553 push/pop 區塊（檔首已全域停用）。

## 初版
- 備份／還原引擎（自製 store-only ZIP、manifest、還原前快照、路徑安全驗證）。
- 群組：Claude、Antigravity、Gemini CLI、VS Code、專案根目錄；安裝偵測。
- GUI：備份／還原／排程／日誌／關於；系統匣、開機自動啟動、每日／每週排程。
- `--tray`、`--smoke`；`build.bat` 提供 build／test／lint／deps。
