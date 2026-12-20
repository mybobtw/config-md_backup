# 測試

## 執行
```bat
build.bat test     :: 預期輸出 ALL PASS (n/n)，結束碼 0
build.bat lint     :: /analyze，無警告
build.bat deps     :: 確認 x64、無 vcruntime／msvcp／ucrt 相依
build\config-md_backup_x64.exe --smoke   :: 印出 smoke ok，結束碼 0
```
測試檔案都建立在 `%TEMP%` 下的假環境（假 home／Program Files／ProgramData／AppData），測完刪除；不會碰真實設定與登錄。`DetectInstalled` 唯一使用真實環境的地方是「不會當掉」的唯讀檢查。

## 單元測試
U1 IsSafeRelPath、U2 Crc32、U3 ZIP 往返（中文名／空檔／1MB）、U4 損毀 ZIP（截斷、垃圾、CRC、重複、加密、method）、U5 ParseManifest、U7 BuildSources（含 VS Code、專案 `.vscode`／`.github`、99 專案上限）、U8 DetectInstalled（假 Env，注入 PATH 與停用登錄；已安裝／未安裝兩種）、U9 DetectSevenZip（注入登錄／檔案存在／PATH：全無、登錄優先、ProgramFiles、PATH）。

## 整合測試
I1 資料夾備份、I2 舊版 .zip 相容（以 `ZipWriter` 由資料夾備份產生）＋指定不存在的 7z.exe 時清楚失敗（日誌含 winget 指令、無殘留、資料夾格式仍可用）＋7z 往返（備份 .7z、解壓縮還原逐位元組比對、暫存資料夾刪除、`DiscardPlan`、損毀 .7z 計畫無效；**找不到 7z.exe 時此段 SKIP**，僅對 %TEMP% 使用真實 7z.exe）、I3 還原到其他位置（逐位元組）、I4 既有檔案改名為 `.bak_時間`（內容與 mtime 保留、同秒重名加 `_1`、日誌「已將原檔更名為」、無快照）、I5 來源／目標被鎖定（無暫存檔殘留；目標被鎖定時原檔更名失敗 → 該檔失敗且內容不變，其餘照常還原）、I6 來源被他人以寫入開啟仍可備份、I7 超過 260 字元路徑、I8 junction（mklink 失敗則 SKIP）、I9 排除目錄、I10 PruneOld、I11 取消、I12 目的地位於來源內被拒、I13 惡意舊版 ZIP（以 `ZipWriter` 製作；`../`、`\\?\` 根、systemRoot 之下的根、非白名單第一層）皆被拒且不寫出界外、I14 257MB 稀疏檔略過、I15 還原基底內 junction 指向外部被拒、I16 備份略過還原產生的 `.bak_時間` 檔（其他 `.bak_x` 照常備份）。

## 工作排程器與 --backup（T1–T4、H1，`tests\engine_test.cpp`）
T1 工作 XML（逸出、每日／每週、StartWhenAvailable／電池／PT2H／IgnoreNew／InteractiveToken／LeastPrivilege、`--backup`、UTF-16 LE+BOM 檔案、觸發程序解析往返）；T2 `schtasks /Query /V` 輸出解析（中文／英文標籤、無法解析時保留原始行、上次結果說明）；T3 `RunProcess`（結束碼、輸出、逾時終止、拒絕含引號路徑、非法工作名稱不執行）；H1 `RunHeadlessBackup`（假環境：成功 0、`keep` 清理、目的地無效 2、7z 缺少 2＋日誌、沒有來源 2、另一執行緒持有 Mutex → 3、來源被鎖定 → 1）。T4 為端到端：預設 SKIP；設定環境變數 `CB_TEST_SCHTASKS=1` 才會以拋棄式名稱 `config-md_backup_test_<pid>` 建立→查詢→更新→刪除，並在同一次執行內刪除，**不會碰真實的 `config-md_backup` 工作或設定檔**：

```bat
set CB_TEST_SCHTASKS=1 && build\engine_test.exe
```

## 未涵蓋
- 偵測清單的群組著色（NM_CUSTOMDRAW）為 GUI 繪製，未在畫面上驗證；7z 的暫存／壓縮／解壓縮流程以真實 7z.exe 在 %TEMP% 測試（需已安裝 7-Zip）。
- 未在真實 `%USERPROFILE%`／Program Files／ProgramData 做原地還原（刻意避免）。
- 「儲存設定」按鈕、未儲存提示與結束詢問、排程頁為 GUI，僅以手動／截圖驗證；真實 `config-md_backup` 工作請在 taskschd.msc 檢視。
- GUI 以手動方式驗證啟動（`--tray` 存活、日誌偵測輸出）；沒有自動化 UI 測試。
- 安裝偵測的各安裝路徑為啟發式，未逐一在各種安裝方式下驗證。

## 設定檔測試（S1–S7，`tests\engine_test.cpp`）
S1 特殊字元（`& < > " '`、中文路徑）往返與存檔不產生 `.ini`；S2 缺少元素用預設值、未知元素／屬性忽略；S3 格式錯誤不當機、保留 `.xml.bad`、記錄訊息；S4 DTD／實體炸彈／外部實體拒絕；S5 超過 1 MB 拒絕；S6 ini 遷移（含 `format=zip`、`zip=0`、更名 `.ini.migrated`）；S7 超出範圍數值夾限與專案數量上限。`--smoke` 另做設定往返，使用暫存資料夾並確認沒有 `.ini`，並以假環境跑一次 `RunHeadlessBackup`（資料夾格式）與工作 XML 產生。
