# 規格

## 技術
- C++17 Win32、MSVC x64、`/MT` 靜態 CRT；唯一的外部相依為 7-Zip 命令列 `7z.exe`（僅 7z 備份與 .7z 還原需要）。輸出 `build\config-md_backup_x64.exe`（檔名固定，版本不入檔名）。
- 版本：VERSIONINFO 的檔案版本與產品版本為建置時間 `YYYYMMDD_HHMMSS`（數值版為 `YYYY,MMDD,HHMM,SS` 由 build.bat 計算）。
- 建置流程不使用 PowerShell：版本時間戳記由 `tools\ts.c` 編成的 `build\ts.exe` 產生（`tools\make-ico.ps1` 僅用於重新產生圖示，不在建置流程中）。
- `build.bat` 僅含 ASCII 與英文 `rem`：cmd 在 UTF-8 批次檔中處理非 ASCII 字元會誤判（沿用 replace-onedrive 的做法）。
- 環境檢查（AGENTS.md 規則 5）不檢查 VC++ 執行階段與 tar：因為 `/MT` 且 .zip 讀取為自製實作，沒有這兩項相依；但新增「7-Zip（7z.exe）」檢查項目。

## 模組
- `src\zip.*`：`Crc32`；`ZipWriter`（僅供測試產生舊版 .zip／惡意 zip；Backup 不再建立 ZIP；store、UTF-8 旗標 0x800、`\`→`/`、上限 65535 筆／4GB-1 → `kErrZipLimit`、CREATE_NEW、Abort 刪檔）；`ZipReader`（EOCD 搜尋最後 65557 位元組；拒絕 ZIP64、disk≠0、越界、中央目錄>64MB、不分大小寫重複名稱 → `kErrBadZip`；僅 method 0、無加密、csize==usize≤256MB；讀取時驗 CRC → `kErrCrc`）。
- `src\engine.*`：來源建構、備份、還原計畫與執行、清理、清單、安裝偵測（已不含排程數學）。
- `src\task.*`：Windows 工作排程器（`schtasks.exe`）封裝：`RunProcess`（CreateProcessW）、`BuildTaskXml`、`CreateTask`／`DeleteTask`／`QueryTask`／`TaskExists`、輸出解析。
- `src\headless.*`：`JobLock`（具名 Mutex）與 `RunHeadlessBackup`（`--backup` 本體，可由測試呼叫）。
- `src\main.cpp`：GUI、系統匣、自動啟動、環境檢查、`--backup`、`--smoke`。

## 群組與路徑
群組：Claude、Antigravity、Gemini CLI、VS Code、專案根目錄（`Options::groups[5]`）。根（root）種類：`home`、`programfiles`、`programdata`、`appdata`（`FOLDERID_RoamingAppData`）、`abs`。壓縮檔內的路徑第一層為根前綴（`home`、`programfiles`、`programdata`、`appdata`、專案為 `pNN_<名稱>`；單一路徑元件）。路徑清單見 README。

## 備份行為
- 目的地必須是絕對路徑，且不可等於或位於任何來源之內。
- 輸出格式：資料夾或 `.7z`（`Backup(…, sevenZip)`；UI 預設 7z；XML 屬性 `format="7z|folder"`，舊版 ini 的 `zip=1/0` 與 `format=zip` 視為 7z／資料夾）。
- 7z 流程：以 `DetectSevenZip` 找 `7z.exe`（找不到 → 失敗並在日誌提示 `winget install --id 7zip.7zip -e`，不崩潰）；先把檔案暫存到 `<目的地>\cfgbak_….partial` 資料夾（與資料夾格式相同的 manifest 版面），再以 `CreateProcessW`（不經 cmd／shell、`CREATE_NO_WINDOW`、引號完整、逾時 30 分鐘、可取消）執行 `7z a -t7z -mx=5 -y <名稱>.7z.partial <暫存>\*`；只有結束碼 0 視為成功（1＝警告也視為失敗），成功後改名為 `.7z`；暫存資料夾無論成敗一律刪除。
- `DetectSevenZip(env, hooks)`：登錄 `HKLM`／`HKCU` `Software\7-Zip` 的 `Path64`／`Path` → `%ProgramFiles%\7-Zip\7z.exe` → `SearchPathW`；`SevenZipHooks` 可注入登錄讀取、檔案存在與 PATH 搜尋供測試；回傳已檢查位置清單。
- 名稱 `cfgbak_<YYYYMMDD_HHMMSS>[_n]`；先寫 `.partial` 再改名。全部來源皆不存在或皆失敗 → 視為失敗並刪除。取消 → 刪除未完成輸出。
- 目錄遞迴：頂層（來源本身）若為 junction 會跟入；內層連結目錄略過；深度>64 略過；排除目錄略過；雲端占位檔（RECALL_ON_DATA_ACCESS／RECALL_ON_OPEN／OFFLINE）略過；`*.cfgbak-tmp-*` 略過；還原時產生的 `*.bak_YYYYMMDD_HHMMSS[_n]` 原檔更名備份略過（不納入新備份）。單檔>256MB 略過（計入「略過」）。
- 讀取：共用 READ|WRITE|DELETE，最多 3 次（間隔 500ms），讀取前後比對大小與修改時間。被獨占鎖定的檔案計入「失敗」。
- `manifest.tsv`（UTF-8 無 BOM、CRLF、以 Tab 分隔）：`cfgbak\t1`、`created`、`computer`、`app`、`root\t<前綴>\t<home|programfiles|programdata|appdata|abs>\t<路徑>`、`file\t<相對路徑（/）>\t<大小>\t<mtime FILETIME>\t<crc 8 位十六進位>`。解析嚴格：標頭、數字、≤64MB、前綴重複或 abs 路徑重疊者拒絕。

## 還原行為
- `PlanRestore`：驗證根（前綴安全；abs 必須是 `X:\` 或 `\\server\share`，不可為 `\\?\`、`\\.\`、不可含 `..`，不可位於 systemRoot 之下）；每個檔案須通過 `IsSafeRelPath`、第一層白名單（Home：.claude／.claude.json／.gemini；ProgramFiles：ClaudeCode；ProgramData：gemini-cli；AppData：Code；Abs：以上加 CLAUDE.md、CLAUDE.local.md、AGENTS.md、GEMINI.md、.mcp.json、.agents、.agent、.vscode、.github）、目標必須嚴格位於根之下、來源存在且大小相符、目標不重複。指定資料夾時 base = `指定資料夾\前綴`。
- `.7z` 還原：`PlanRestore` 以 `7z x -y -snl- -o<暫存> <封存>` 解壓縮到備份所在資料夾下全新唯一的 `.cfgbak_extract_<時間>_<pid>`（該處無法建立時改用 `%TEMP%`），再走與資料夾格式相同的計畫流程（白名單、不安全路徑、根目錄驗證，以及暫存內檔案含 reparse point 即拒絕）；解壓縮非 0 結束碼＝計畫無效。暫存資料夾於 `ExecuteRestore` 結束（成功、失敗、取消）或 `DiscardPlan` 時以 `RmTree` 刪除（不跟入連結）。舊版 `.zip` 仍以 `ZipReader` 直接讀取。
- `ExecuteRestore(plan, opt)`（不再有快照，已移除 `cfgbak_prerestore_`）：逐檔驗 CRC → 寫 `<目標>.cfgbak-tmp-<pid>` → 若目標已存在，先把原檔更名為 `<目標>.bak_YYYYMMDD_HHMMSS`（同資料夾；重名加 `_1`、`_2`…；更名保留原 mtime／屬性）→ 將暫存檔改名為目標（遇 5/32/33 重試）→ 還原後再驗 CRC。原檔更名失敗（被鎖定等）→ 該檔標為失敗且不寫入；更名成功但寫入失敗 → 嘗試把原檔改回原名並記錄。成功時日誌顯示「已將原檔更名為 <新檔名>」。`.bak_*` 檔案留在工具目錄（例如 `.claude\skills`）內，程式不會自動刪除，請使用者確認後自行刪除；它們不會被後續備份納入。永不刪除多餘檔案。
- 連結防護：還原基底（家目錄、指定資料夾等）本身可為 junction／符號連結；但自基底（不含）往下到目標檔案（含）之間，任何已存在的元件若帶 `FILE_ATTRIBUTE_REPARSE_POINT` 即拒絕，訊息「目標路徑含符號連結或交接點，已拒絕」。`PlanRestore` 先檢查（列入 rejected）；`WriteTarget` 於寫入當下（建立目錄前後）再檢查一次以降低 TOCTOU 風險（失敗計入 failed，錯誤碼 `kErrReparse`）。
- `PruneOld(keep)`：僅處理名稱嚴格符合 `cfgbak_########_######[_n]`（資料夾、`.7z` 或舊版 `.zip`）者，不動 `.partial` 與其他名稱。

## 排程（Windows 工作排程器）與 --backup
**設計決策**：AGENTS.md 規則 9（內建排程）與規則 10（排程啟用時關閉視窗縮到系統匣）已由使用者明確改為「使用 Windows 工作排程器」而取代：程式不再內建排程（已移除 20 秒計時器、`SchedTick`、喚醒補跑、`sched_last`／補跑邏輯、「立即執行一次」排程路徑與引擎排程數學及其測試 U6）。**關閉視窗（X）現在即結束程式**（有備份／還原進行中或備份設定尚未儲存時會先詢問）；最小化仍縮到系統匣；系統匣選單保留「開啟主視窗／立即備份／結束」。規則 11（開機自動啟動 `--tray`，寫 HKCU Run）維持不變，勾選後立即套用。

- 排程頁：每日／每週選項、星期、時、分；「建立／更新排程工作」（橘）、「移除排程工作」（紅）、「重新整理狀態」（青）；狀態區顯示工作存在與否、排程內容、下次執行時間、上次結果；備註「排程以『已儲存』的備份設定執行，請先在備份頁按儲存設定」。
- 建立：`TaskSpec` → `BuildTaskXml`（Task Scheduler 1.2、UTF-16 LE + BOM 暫存檔 `%TEMP%\config-md_backup_task_<pid>_<tick>.xml`，用完刪除）：`CalendarTrigger`（`ScheduleByDay` `DaysInterval=1` 或 `ScheduleByWeek` 指定星期）、`StartBoundary` = 本機今天日期 + 所選時間（`YYYY-MM-DDTHH:MM:00`）；`Settings`：`StartWhenAvailable=true`、`DisallowStartIfOnBatteries=false`、`StopIfGoingOnBatteries=false`、`ExecutionTimeLimit=PT2H`、`MultipleInstancesPolicy=IgnoreNew`、`Enabled=true`；`Principal`：目前使用者（`GetUserNameExW(NameSamCompatible)`＝`DOMAIN\user`）、`LogonType=InteractiveToken`、`RunLevel=LeastPrivilege`（不需系統管理員）；`Exec`：`Command`＝本程式完整路徑、`Arguments`＝`--backup`、`WorkingDirectory`＝程式資料夾。所有動態值一律 `XmlEscape`；工作名稱為常數 `config-md_backup`，命令列只含常數、驗證過的名稱與暫存檔路徑（不含使用者可控字串）。
- 以 `schtasks.exe`（`GetSystemDirectoryW` 下）經 `CreateProcessW` 執行（不經 cmd.exe、`CREATE_NO_WINDOW`、引號完整、擷取 stdout／stderr、逾時 30 秒）：`/Create /TN config-md_backup /XML <暫存檔> /F`、`/Delete /TN config-md_backup /F`、`/Query /TN config-md_backup /XML`（解析觸發程序）、`/Query /TN config-md_backup /FO LIST /V`（下次執行時間、上次結果；中英文標籤寬鬆比對，失敗時顯示原始行）。輸出依 OEM 碼頁轉碼。失敗訊息（結束碼與 stderr）寫入日誌頁；成功不跳視窗。
- 排程頁預填值：`config-md_backup.xml` 的 `<schedule mode day hour minute>` 僅在按「建立／更新排程工作」時以「讀出已儲存設定 → 只改排程欄位 → 寫回」更新（尚無設定檔或格式錯誤時不建立／不覆寫）；開啟「排程」頁時若工作已存在，以工作內的實際觸發程序為準。舊版的 `enabled`、`last` 屬性（及 ini 的 `sched_en`、`sched_last`）讀入時忽略，不再寫出。
- `--backup`（`RunHeadlessBackup`）：不建立視窗與系統匣、不顯示任何訊息框；載入「已儲存」的 XML（位置規則同 GUI；不存在則用預設值；格式錯誤 → 結束碼 2），以 `cb::Backup`（群組／格式／排除／專案／目的地）備份，再 `PruneOld(keep)`，記錄寫入 `config-md_backup.log`。結束碼：0＝成功數>0 且失敗數=0；1＝有失敗；2＝致命（目的地非絕對路徑、7z 格式但找不到 `7z.exe`、沒有任何可備份來源、設定檔損毀）；3＝另一個備份工作執行中。互斥：具名 Mutex `Local\config-md_backup_x64_job`（`JobLock`，GUI 備份工作與 `--backup` 共用，於工作執行緒取得與釋放）。不需互動式桌面（僅以登入使用者身分執行）。

## 安裝偵測（啟發式，未逐一驗證）
`DetectInstalled(env, hooks)`，唯讀，回傳每群組 `installed`、`evidence` 與 `checked`（已檢查位置清單），任一條件成立即視為已安裝；不使用 where.exe、不啟動子程序。
- Claude：`%USERPROFILE%\.claude`、PATH 有 claude.exe／claude.cmd、`%LOCALAPPDATA%\Programs\claude`、`C:\Program Files\ClaudeCode`。
- Antigravity：`%USERPROFILE%\.gemini\antigravity`、`%LOCALAPPDATA%\Programs\Antigravity`、PATH 有 antigravity.cmd／exe。
- Gemini CLI：PATH 有 gemini.cmd／exe、`%APPDATA%\npm\gemini.cmd`、`%USERPROFILE%\.gemini\settings.json`。
- VS Code：`%LOCALAPPDATA%\Programs\Microsoft VS Code\Code.exe`、`C:\Program Files\Microsoft VS Code\Code.exe`、PATH 有 code.cmd、HKCU／HKLM Uninstall 的 DisplayName 含「Visual Studio Code」、`%APPDATA%\Code\User`。
以上路徑為啟發式，未逐一驗證（各程式的實際安裝位置可能因版本與安裝方式而異）。

## 環境檢查
`CheckEnv()` 一律回傳「全部」檢查項目（新增「工作排程器（schtasks.exe）」＝`%SystemRoot%\System32\schtasks.exe` 是否存在，以及資訊項目「排程工作」＝是否已建立 `config-md_backup`），每項含名稱、狀態（OK／資訊／警告／問題）、說明與修正指令（有問題時）：OS 版本（build>=17763）、使用者資料夾存在、備份位置可寫入、受控資料夾存取、磁碟剩餘空間（>=200MB）、備份位置不在 OneDrive（API 金鑰外洩風險）、程式資料夾可寫入，「7-Zip（7z.exe）」（找到顯示路徑；找不到為問題，修正指令 `winget install --id 7zip.7zip -e`），以及相關程式安裝偵測（Claude、Antigravity、Gemini CLI、VS Code，沿用 `DetectInstalled`；項目名稱「程式偵測：X」；已安裝顯示證據路徑，未安裝顯示「未安裝（已檢查：…，皆未找到）」，列出 `Installed.checked`（已檢查的路徑／PATH 名稱／登錄），僅為「資訊」，不算問題；「仍可手動勾選備份」只在清單末端註記一次）。
- 手動：「日誌」頁按「檢查環境」，結果顯示於頁面上方的報表式 ListView 表格（欄位：狀態／檢查項目／結果／修正指令；狀態 ✔ 正常／ℹ 資訊／⚠ 警告／✘ 問題，以 NM_CUSTOMDRAW 著色），選取列時完整修正指令顯示於底部狀態列；「複製結果」或 Ctrl+C 將全部列以 Tab 分隔複製；不使用訊息視窗。
- 啟動自動檢查：完整清單寫入日誌並填入「日誌」頁表格；有警告／問題時只以系統匣氣泡（所有模式）與狀態列「環境檢查：N 個問題，請至日誌頁查看」提示，不跳視窗、不強制切換頁籤。未偵測到程式不觸發提示。
- 設計決策：AGENTS.md 規則 5 原訂「彈出提示視窗並提供安裝指令」，使用者已明確要求本檢查改為僅在程式內顯示（不使用彈出視窗），安裝／修正指令改列於「日誌」頁表格中。

## 偵測清單配色
備份頁偵測清單以 `NM_CUSTOMDRAW` 依群組著色（`kGroupText`／`kGroupBack` 常數：Claude 橘、Antigravity 藍、Gemini CLI 綠、VS Code 紫、專案灰）；選取列維持系統選取色。群組核取方塊文字色未著色（核取方塊的 WM_CTLCOLORBTN 在視覺樣式下不可靠）。

## 系統整合
設定檔與日誌在執行檔旁（不可寫時 `%LOCALAPPDATA%\config-md_backup`）。單一執行個體：`Local\config-md_backup_x64_single`（重複啟動時以 `WM_APP_SHOW` 喚醒既有視窗後結束；既有視窗尚未建立時第二個實例直接結束）；備份工作互斥：`Local\config-md_backup_x64_job`。自動啟動：HKCU Run 值 `config-md_backup` = `"<exe>" --tray`。

## 設定檔（XML）
- 位置：執行檔旁 `config-md_backup.xml`（不可寫入時 `%LOCALAPPDATA%\config-md_backup`）；UTF-8，含 XML 宣告。實作於 `src\settings.h/.cpp`（`cb::Settings`、`LoadSettings`、`SaveSettings`、`ParseSettingsXml`、`BuildSettingsXml`），使用 XmlLite（`xmllite.dll`，Windows 內建，不新增第三方相依）。
- 結構：`<config version="1">` → `<backup dest format="7z|folder" keep>`（內含 `<groups claude antigravity geminicli vscode project/>`、`<exclude><dir>…</dir></exclude>`、`<projects><project>…</project></projects>`）與 `<schedule mode="daily|weekly" day hour minute/>`（排程頁預填值，只由「建立／更新排程工作」寫入；舊的 `enabled`／`last` 讀入時忽略）。路徑依 XML 規則跳脫（`& < > " '`）。`<groups>` 不存在表示尚未選擇（第一次執行才依偵測結果預設）。開機自動啟動存於登錄 Run 鍵，不在設定檔內。
- 強化：禁止 DTD（`DtdProcessing_Prohibit`，拒絕實體炸彈與外部實體）、檔案上限 1 MB、元素深度上限 16、忽略未知元素與屬性、數值夾限（keep 0–9999、day 0–6、hour 0–23、minute 0–59、專案最多 99）、缺少元素用預設值。格式錯誤：記錄「設定檔格式錯誤，已使用預設值」、複本存為 `.xml.bad`、使用預設值，不會當機。
- 儲存時機：**只有**備份頁「儲存設定」按鈕（及結束時詢問「是」）會寫入備份設定；沒有任何自動儲存（勾選、離開欄位、新增／移除專案、開始備份、結束、登出皆不寫檔）。一鍵備份使用畫面目前的值但不寫入 XML。畫面與已儲存狀態不同時，備份頁顯示「● 設定尚未儲存」；關閉／結束時有未儲存變更會詢問一次（儲存／不儲存／取消），Windows 登出不詢問也不儲存。
- 儲存：寫入 `.tmp` 後以 `MoveFileExW(REPLACE_EXISTING|WRITE_THROUGH)` 取代。程式只寫 XML，不再寫 ini。
- 遷移：XML 不存在而 `config-md_backup.ini` 存在時，匯入一次（含 `format=zip` → 7z）、寫出 XML，並將 ini 更名為 `config-md_backup.ini.migrated`，記入日誌。
- `--smoke` 使用暫存資料夾，不碰真實設定與排程；含設定存取往返（確認存檔不產生 `.ini`）、以假環境執行 `RunHeadlessBackup`（資料夾格式、獨立 Mutex 名稱）與工作 XML 產生。

## 關於頁與圖像資源
- 資源：`1` 圖示 `app.ico`、`2` RCDATA `logo.png`（「關於」左側 128x128）、`3` RCDATA `bobtw-logo.png`（「關於」右下角 153x190，RGBA 透明）、`4` RCDATA `bobtw-watermark.png`（浮水印，RGBA 透明，412x512）。以 GDI+ 載入。
- 浮水印：啟動時預先繪製兩張 900x620 整頁底圖快取（`COLOR_BTNFACE` + 置中、高 420 px、不透明度 `kWatermarkAlpha`＝26/255≈10% 的浮水印；「關於」版再烘焙左側標誌與右下角 Bob.tw 標誌），於主視窗 `WM_ERASEBKGND` 以 BitBlt 繪製（`WS_CLIPCHILDREN` 排除子控制項），五個分頁皆可見。靜態文字（STATIC）於 `WM_CTLCOLORSTATIC` 回傳以底圖建立的圖樣筆刷並對齊座標，看起來為透明；核取／選項鈕沿用佈景主題的父視窗背景；SysLink 使用 `LWS_TRANSPARENT`。文字變更改走 `SetCtlText`（先隱藏並重畫該區底圖再顯示），避免殘影。Edit／ListView／ListBox／ComboBox／進度列維持不透明（會遮住浮水印）；唯讀日誌 EDIT 維持白底。底圖與筆刷於結束時釋放；`--smoke` 不建立任何 UI／底圖。
- `tools\make-bobtw-logo.py` 由 `D:\AI-Prj\Bob.tw-logo.webp` 產生去底 PNG（需 Pillow；僅重新產生圖檔時需要）。用法：`python -I tools\make-bobtw-logo.py <來源.webp> [輸出.png [最大邊長]]`；預設輸出 `res\bobtw-logo.png`（256 px）；浮水印為 `... res\bobtw-watermark.png 512`。
