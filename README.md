<p align="center"><img src="res/logo.png" width="128" alt="config-md_backup"></p>

# config-md_backup

Windows x64 桌面工具：一鍵備份與還原 AI 工具的設定檔（Claude、Antigravity、Gemini CLI、VS Code，以及專案根目錄／Manus 自訂工作區）。

## 功能

- 「日誌」頁上方的環境檢查表格（狀態／檢查項目／結果／修正指令，可複製）列出全部檢查項目與結果（OS 版本、資料夾權限、磁碟空間、OneDrive、各程式是否安裝），問題附修正指令。
- 自動偵測相關程式是否已安裝（啟發式、唯讀），未偵測到的群組預設不勾選，仍可手動勾選。
- 備份 .md／.json／.env 與 skills／agents／commands 等目錄，保留相對目錄結構；不存在的路徑自動略過，日誌顯示成功／略過／失敗明細。
- 輸出為時間戳記資料夾或 .7z 壓縮檔（預設 7z，呼叫外部 7-Zip 的 `7z.exe`）；可設定保留份數。舊版 .zip 備份仍可還原。
- 一鍵還原：還原到原始位置或指定資料夾；PC 上已存在的同名檔案不覆蓋，而是先更名為 `<原檔名>.bak_YYYYMMDD_HHMMSS` 再寫入（不再建立快照；`.bak_` 檔案不會自動刪除，需自行清理）；拒絕不安全路徑。
- 備份設定只在按「儲存設定」時寫入 `config-md_backup.xml`（沒有自動儲存；未儲存時畫面提示，結束時詢問）。
- 每日／每週排程改由 **Windows 工作排程器**執行（「排程」頁建立／移除工作 `config-md_backup`，到時間以 `--backup` 無視窗備份，不需常駐）；系統匣、最小化縮到系統匣、開機自動啟動（`--tray`）。
- 備份頁偵測清單依群組著色（Claude 橘、Antigravity 藍、Gemini CLI 綠、VS Code 紫、專案灰）。
- GUI：全域 14px 字型，備份（藍）／還原（綠）／排程（橘）／日誌（紫）／關於（灰）色彩區分。

## 備份範圍

| 群組 | 路徑 |
|---|---|
| Claude | `%USERPROFILE%\.claude\{settings.json,CLAUDE.md,skills,agents,commands}`、`%USERPROFILE%\.claude.json`、`C:\Program Files\ClaudeCode\{managed-settings.json,managed-settings.d}` |
| Antigravity | `%USERPROFILE%\.gemini\{AGENTS.md,GEMINI.md,config,antigravity\skills,antigravity-cli\skills,skills}` |
| Gemini CLI | `%USERPROFILE%\.gemini\{settings.json,.env}`、`C:\ProgramData\gemini-cli` |
| VS Code | `%APPDATA%\Code\User\{settings.json,keybindings.json,mcp.json,snippets,prompts}`（不含 extensions 與 state.vscdb） |
| 專案根目錄 | `CLAUDE.md`、`CLAUDE.local.md`、`AGENTS.md`、`GEMINI.md`、`.mcp.json`、`.claude\`、`.agents\`、`.agent\`、`.gemini\`、`.vscode\`、`.github\copilot-instructions.md` |

## 建置（MSVC x64）

```bat
build.bat          :: 建置 build\config-md_backup_x64.exe
build.bat test     :: 編譯並執行 tests\engine_test.cpp（結束碼 = 失敗數）
build.bat lint     :: /analyze 靜態分析
build.bat deps     :: 檢查 x64 與無 vcruntime／msvcp／ucrt 相依
```

需要 Visual Studio（含 C++ x64 工具）。建置不使用 PowerShell（時間戳記由 `tools\ts.c` 產生）。不需數位簽章。以 `/MT` 靜態連結，執行時不需安裝 VC++ 可轉散布套件。

## 下載

預先建置的 `config-md_backup_x64.exe` 發佈於本儲存庫的 GitHub Releases（版本號格式 `YYYYMMDD_HHMMSS`）。程式未經數位簽章，SmartScreen 可能顯示警告。

## 外部相依：7-Zip
7z 備份與還原 .7z 需要 7-Zip 的命令列 `7z.exe`（資料夾格式與舊版 .zip 還原不需要）。程式依序尋找：登錄 `HKLM`／`HKCU` 的 `Software\7-Zip` 的 `Path64`／`Path` → `%ProgramFiles%\7-Zip\7z.exe` → PATH。找不到時「日誌」頁環境檢查表格顯示問題與安裝指令：

```
winget install --id 7zip.7zip -e
```

## 執行

```bat
build\config-md_backup_x64.exe            :: 開啟主視窗
build\config-md_backup_x64.exe --tray     :: 啟動後隱藏在系統匣（開機自動啟動使用）
build\config-md_backup_x64.exe --smoke    :: 無視窗自我測試（假環境，印出 smoke ok，結束碼 0/1）
build\config-md_backup_x64.exe --backup   :: 無視窗備份（工作排程器呼叫；讀取「已儲存」的設定）
```

`--backup` 結束碼：`0` 成功（成功數>0 且無失敗）、`1` 有檔案失敗、`2` 致命錯誤（設定檔損毀、目的地無效、7z 格式但找不到 `7z.exe`、沒有任何可備份的檔案）、`3` 已有另一個備份工作執行中（具名 Mutex `Local\config-md_backup_x64_job`）。找不到設定檔時使用預設值。結果寫入 `config-md_backup.log`。

### 排程（Windows 工作排程器）
在「排程」頁選每日／每週與時間，按「建立／更新排程工作」：程式產生工作 XML，以 `schtasks.exe /Create /TN config-md_backup /XML … /F` 建立（目前使用者、不需系統管理員、錯過時間會在下次可執行時補跑、電池供電也執行）。排程以**已儲存**的備份設定執行，請先在備份頁按「儲存設定」。驗證：開啟 `taskschd.msc` →「工作排程器程式庫」→ `config-md_backup`，可看到觸發程序、動作（`config-md_backup_x64.exe --backup`）與上次結果；也可在「排程」頁按「重新整理狀態」。

設定檔 `config-md_backup.xml`（UTF-8 XML，使用 Windows 內建 XmlLite；舊版 `config-md_backup.ini` 首次啟動時自動匯入並更名為 `.ini.migrated`）與記錄檔 `config-md_backup.log`（5MB 輪替）放在執行檔旁；該資料夾不可寫入時改放 `%LOCALAPPDATA%\config-md_backup`。預設備份目的地為 `%USERPROFILE%\config-md_backup`。

## 安全提醒

備份內含 `.env` 的 API 金鑰與帳號資訊（例如 `.claude.json`）。**請勿把備份目的地放在 OneDrive 或其他雲端同步資料夾**，並妥善保管備份檔。

## 文件

`docs\spec.md`（規格）、`docs\usage.md`（使用說明）、`docs\testing.md`（測試）、`docs\changelog.md`（變更記錄）。

## 作者與授權

- 作者：嘸用
- GitHub：https://github.com/mybobtw
- 授權：凡用於推廣 https://web.ija.one 者，形式不限，所有檔案皆可自由使用、修改與散佈。（見 `license.txt`）
