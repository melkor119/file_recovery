# NTFS Deleted File Scanner

A low-level Windows tool that reads physical disks directly to find **deleted files on NTFS volumes** and reconstruct their original paths, without using any filesystem APIs.

Everything is parsed by hand from raw sectors: partition tables, the NTFS boot sector, Master File Table (MFT) records, attribute chains and data runlists.

> **Read-only.** The tool opens disks with `GENERIC_READ` only and never writes to them.

---

## Features

- **Raw disk access** – enumerates every physical disk via SetupAPI and reads sectors directly
- **Partition discovery** – parses the protective MBR and GPT, and scans **every** basic data partition on each disk
- **NTFS parsing from scratch** – boot sector geometry, MFT records, attributes and `$FILE_NAME` entries
- **Fragmented MFT support** – decodes non-resident data runlists (variable-length, signed relative offsets, sparse runs)
- **Integrity checks** – Update Sequence Array fixups detect torn writes, and every field is bounds-checked, so corrupt records are skipped instead of crashing the scan
- **Path reconstruction** – walks parent references up to the root and uses MFT **sequence numbers** to detect reused records, so it doesn't report wrong paths
- **Drive letters and disk names** – maps partitions to drive letters and identifies disks by number and model through storage IOCTLs
- **Unicode-correct output** – UTF-16 names become a UTF-8 report with a BOM; hard links and 4K-sector disks are handled

---

## Example output

```
===== Drive: C: | Disk 0 (Samsung SSD 980 PRO 1TB) | Partition LBA: 1052672 =====
[52341] C:\Users\User\Desktop\photo.jpg
[52388] C:\Users\User\OldProject\main.cpp  (via deleted folder)
[53102] <DIR> C:\Users\User\OldProject  (via deleted folder)
[60012] C:<?4410>\notes.txt  [unresolved: parent slot 4410 was reused (seq 3 vs 7)]
[61877] C:<?9921>\draft.docx  [unresolved: parent record 9921 not found]

===== Drive: D: | Disk 0 (Samsung SSD 980 PRO 1TB) | Partition LBA: 976773120 =====
[1287] D:\Games\SteamLibrary\steamapps\downloading\730\pak01_042.vpk
[1290] D:\Games\SteamLibrary\steamapps\downloading\730\pak01_043.vpk
```

| Marker | Meaning |
|---|---|
| `[52341]` | MFT record number |
| `<DIR>` | The deleted entry is a directory |
| `(via deleted folder)` | The path passes through a folder that was also deleted (but not reused) |
| `<?4410>` | Resolution stopped at record 4410; the part after it was reconstructed |
| `[unresolved: ...]` | Why the full path couldn't be rebuilt |

---

## How it works

```
Physical disk
 └─ MBR (LBA 0) → GPT header (LBA 1) → partition entry array
     └─ for each Basic Data partition:
         └─ NTFS boot sector → cluster size, record size, MFT location
             └─ $MFT record 0 → $DATA runlist (where every MFT fragment lives)
                 └─ Pass 1: read every MFT record
                       • apply USA fixups, skip torn/corrupt records
                       • keep deleted records + all directories
                       • collect every $FILE_NAME (name + parent reference)
                 └─ Pass 2: for each deleted record
                       • walk parent → parent → … → root (record 5)
                       • check sequence numbers at every step
                 └─ Append results to the report
```

### Why sequence numbers matter
When a file or folder is deleted, NTFS can reuse its MFT slot for something new. Every file reference stores a 16-bit **sequence number** next to the record number. If the number in a child's parent reference doesn't match the parent record's current one, the slot has been reused, and following it would attach the file to the wrong folder. Windows increments the sequence number when a record is freed, so a deleted-but-not-reused folder shows `seq + 1`, and the tool accepts that case.

---

## Building

**Requirements**
- Windows 10/11
- Visual Studio 2022 with the *Desktop development with C++* workload
- C++20 (`/std:c++20`), x64

**Steps**
1. Clone the repository
   ```
   git clone https://github.com/melkor119/file_recovery
   ```
2. Open the solution in Visual Studio, or create an empty C++ console project and add every `.cpp` / `.h` file
3. Set **Project → Properties → C/C++ → Language → C++ Language Standard** to **ISO C++20**
4. Build with **Release | x64**

`setupapi.lib` is linked automatically through `#pragma comment`.

---

## Usage

Raw disk access needs **administrator rights**.

1. Right-click the executable → **Run as administrator** (or run Visual Studio as administrator)
2. The tool scans every disk and every NTFS partition, printing progress to the console
3. When it finishes, a save dialog asks where to write the report (`.txt`, UTF-8)
4. A summary and the total scan time are printed at the end:
   ```
   Scan took 12.4809 ms
   Volumes scanned: 2  Records kept: 48213  Deleted entries: 3120  Full paths: 2874  Unresolved: 246
   ```

---

## Project structure

```
├─ main.cpp            Flow: enumerate disks → scan partitions → save report
├─ ntfs_structs.h      Packed on-disk structures and constants
├─ disk.h / .cpp       Disk enumeration, sector size, disk number/model, drive letters
├─ gpt.h / .cpp        MBR/GPT parsing → list of NTFS candidate partitions
├─ ntfs.h / .cpp       USA fixups, $FILE_NAME parsing, MFT scan (ScanVolume)
├─ paths.h / .cpp      Path reconstruction with sequence-number validation
├─ report.h / .cpp     Save dialog and report writing
├─ timer.h             Timer internals
└─ util.h / .cpp       Bounds checking, UTF-16 → UTF-8, string helpers
```

---

## Limitations

- **Lists deleted files; doesn't recover them.** File contents aren't extracted.
- **GPT disks only.** MBR-partitioned disks are skipped.
- **Live volumes.** Scanning a mounted volume reads a snapshot that may change while the scan runs.
- **`$ATTRIBUTE_LIST`.** MFTs whose runlist continues in an attribute list aren't fully covered (reported in the console).
- **Extension records** are skipped. `$FILE_NAME` almost always lives in the base record, so this rarely matters.
- **Path accuracy.** A path can only be rebuilt while its parent records still exist; otherwise the entry is marked unresolved instead of guessed.

---

## TODO

- [ ] Parse `$STANDARD_INFORMATION` for timestamps (created / modified / deleted)
- [ ] Parse deleted records' `$DATA` attribute (resident and non-resident)
- [ ] Check runs against `$Bitmap` to estimate recoverability (full / partial / overwritten)
- [ ] Extract recoverable files to another drive
- [ ] MBR partition table support
- [ ] Follow `$ATTRIBUTE_LIST` for heavily fragmented MFTs

---

## Disclaimer

This is an educational project for learning NTFS internals. Only run it on disks you own or are authorised to inspect.
