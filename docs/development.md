# 개발

## 준비

- Windows 11 x64(Windows Sandbox 기능이 켜진 Pro/Enterprise). VM을 실제로 켜는 시험에 필요하다.
- Visual Studio 2022 또는 Build Tools: MSVC x64, CMake 3.25+, Ninja("C++를 사용한 데스크톱 개발").
- Windows PowerShell 5.1(실행기와 실행기 시험).
- Python 3.11+와 `jsonschema`(선택, `tests/test_*.py`).

## 빌드

```powershell
.\scripts\build-dbi.ps1             # 구성 + 빌드 + ctest
.\scripts\build-dbi.ps1 -SkipTests  # 빌드만
.\scripts\build-dbi.ps1 -Fresh      # 처음부터 다시 구성·빌드
.\scripts\build-dbi.ps1 -Configuration Release   # 최적화한 프로그램(릴리스) → tmp\build\windows-x64-release
```

- `build-dbi.ps1`은 `vswhere`로 MSVC를 찾고 VS 개발자 셸을 연 뒤 CMake 프리셋 `windows-x64-debug`(Ninja)로 빌드한다. `-Configuration Release`면 프리셋 `windows-x64-release`를 쓴다.
- 결과물은 `tmp\build\windows-x64-debug\`에 생긴다(Release는 `tmp\build\windows-x64-release\`). CMake는 빌드 폴더가 저장소의 `tmp\` 밖이면 멈춘다. 도구의 임시 파일도 `tmp\build-tool-temp\`에 둔다.
- 기본은 Debug다. 다른 스크립트는 Debug 빌드 폴더를 기본으로 쓴다. 남에게 줄 묶음만 Release로 빌드한다([배포 묶음](#배포-묶음)).
- 처음 구성할 때 nlohmann/json 3.12.0을 `tmp\deps\`로 받아 SHA-256을 확인한다.
- 컴파일 옵션: C++20, `/W4 /WX /permissive- /utf-8 /EHsc`, `UNICODE`. 정적 CRT(`/MT`, Debug는 `/MTd`)를 쓴다. 게스트에는 Visual C++ 런타임이 없기 때문이다.

직접 CMake를 쓸 때:

```powershell
cmake --preset windows-x64-debug
cmake --build --preset windows-x64-debug --parallel 4
ctest --preset windows-x64-debug
```

Release는 프리셋 이름만 `windows-x64-release`로 바꾼다.

## 시험

| 종류 | 위치 | 필요한 것 |
|---|---|---|
| C++ 시험 | `tests/native/*_tests.cpp` | 대부분 순수 단위 시험. 일부(`owned_workspace_and_real_ipc` 등)는 실제 broker·named pipe·관리자 권한을 쓴다 |
| 실행기 오프라인 시험 | `tests/launcher/*.ps1` | VM 없음. 실행기 함수를 AST로 꺼내고 dbictl·에이전트·시계를 흉내 낸다 |
| Python CLI 시험 | `tests/test_*.py` | 빌드한 실행 파일과 조회 스냅숏. 결과는 `tmp\` 아래에만 쓴다 |

```powershell
ctest --preset windows-x64-debug -R "invariants|rules|policy|offline"   # 일부만
ctest --preset windows-x64-debug -E owned_workspace_and_real_ipc       # 다른 VM이 켜져 있을 때
```

- 전체 시험은 48개다(2026-12-03, WDK 패키지를 받아 둔 Debug 빌드의 `ctest --preset windows-x64-debug` 기준). WDK 없이 빌드하면 드라이버 묶음 시험(`wintainer_display_package`)이 빠진다.
- 다른 Wintainer VM이 켜져 있으면 `owned_workspace_and_real_ipc`가 실패할 수 있다(그 broker가 창 자리를 쥔다).
- 2026-12-03에 더한 시험 둘은 VM 없이 돈다.
  - `guest_jobs_exec_and_copy`(`tests/native/agent_jobs_tests.cpp`): 게스트 에이전트의 작업(출력과 종료 코드를 돌려주는 `exec`, 공유를 거치는 `cp`)을 이 PC의 `cmd.exe`와 `%TEMP%` 아래 폴더로 시험한다.
  - `launcher-mcp-offline-tests`(`tests/launcher/launcher-mcp-offline-tests.ps1`): MCP 서버를 명령줄 대역과 함께 돌려 프로토콜 응답, 도구마다 명령줄에 넘기는 인자, 이 PC의 경로를 허용한 폴더 안에서만 쓰는 규칙을 본다.
  - 이 둘은 VM 없이 돈다. VM에서의 확인은 따로 했다: 2026-12-03에 실험실 VM에서 `exec`·`cp`·화면 조작 명령·MCP 서버를 실제로 돌려 봤다([변경 기록](../CHANGELOG.md)).
- `actual_execution_identity_boundaries`와 `owned_build_worker_lifetime`이 빌드 직후 첫 실행에서 `cleanup_error`(82)로 실패하던 것은 2026-12-03에 고쳤다. 작업자를 50 ms 간격으로만 살펴서, 그보다 빨리 끝나는 작업자와 함께 뜬 콘솔 호스트 프로세스를 놓쳤다. 지금은 시작 뒤 100 ms 동안 쉬지 않고 살핀다. 고친 뒤 빌드 직후 전체 시험을 여러 번 돌려 모두 통과했다.

## 배포 묶음

```powershell
.\scripts\package-wintainer.ps1 [-Build DIR] [-Output DIR] [-Root DIR] [-NewLayer] [-Zip]
```

빌드 결과물, 게스트 프로그램, 프로파일·계약, 실행기, MCP 서버(`wintainer-mcp.ps1`·`.cmd`)를 `tmp\dist\Wintainer-<시각>` 한 폴더로 모은다. `manifest.json`에 파일 해시, 레이어 지문, 게스트 페이로드 해시, 빌드 정보를 남긴다. 호스트에는 아무것도 설치하지 않는다.

### 릴리스 묶음

남에게 줄 묶음은 Release로 빌드한 폴더에서 만들고 zip까지 낸다.

```powershell
.\scripts\build-dbi.ps1 -Configuration Release
.\scripts\package-wintainer.ps1 -Build "$PWD\tmp\build\windows-x64-release" -NewLayer -Zip -Root '%LOCALAPPDATA%\Wintainer\root'
```

- `-Build`에는 Release 빌드 폴더를 준다(위는 저장소 폴더에서 실행할 때의 전체 경로다).
- `-Root`는 묶음의 `wintainer.json`에 적히는 작업 폴더(root)다. 환경 변수를 넣을 수 있고, 그 변수는 묶음을 실행하는 PC에서 풀린다. 그래서 zip 하나를 어느 PC에서나 쓰고, 사용자마다 작업 폴더가 한 곳으로 정해진다. `-Root`를 빼면 빌드한 PC의 경로(저장소의 `tmp\l0-product-b`)가 적힌다.
- `-NewLayer`가 필요한 이유: Release 빌드의 부트스트랩(`DbiBoot.exe`)은 고정해 둔 Debug 빌드의 것과 다르다([레이어 입력 고정](#레이어-입력-고정)). Wintainer를 쓴 적이 없는 PC는 어차피 레이어를 새로 준비한다.
- `-Zip`은 묶음 폴더와 함께 `<폴더>.zip`과 `<폴더>.zip.sha256`을 만든다.
- 프로그램에는 코드 서명을 하지 않는다. 내려받은 zip에는 Windows SmartScreen이 경고할 수 있다. 받는 쪽은 풀기 전에 zip의 속성 창에서 '차단 해제'를 하거나 소스에서 빌드한다. 릴리스를 알릴 때 이 점을 그대로 적는다.
- 받는 쪽의 설치 순서는 [시작하기의 zip으로 받아 쓰기](getting-started.md#zip으로-받아-쓰기)에 있다: 자기 폴더에 풀고(Program Files나 Windows 아래는 안 된다), 그 폴더에서 관리자 PowerShell을 열어 `.\wintainer run`.

### 레이어 입력 고정

`DbiBoot.exe`는 레이어에 들어가는 유일한 제품 파일이다. 이 파일이 바뀌면 그 묶음을 쓰는 모든 PC가 다음 시작에서 새 레이어를 만든다(수 분, 디스크 사용). 그래서 `scripts/layer-inputs.json`에 해시를 고정한다.

- 저장소를 어느 폴더에 받아도 같은 바이트가 나오게 빌드한다(`CMakeLists.txt`의 DbiBoot 부분).
  - 릴리스 CRT, `NDEBUG`, `_ITERATOR_DEBUG_LEVEL=0`: Debug CRT·STL·nlohmann/json의 assert는 헤더의 전체 경로를 실행 파일에 넣는다.
  - 디버그 정보 없음, `/Brepro`, `/experimental:deterministic`, `/pathmap:<저장소>=\wintainer`: `.obj`가 자기 경로를 기록하고, `/Brepro`가 그것을 PE 시각·재현 항목의 해시에 넣는다.
  - 서로 다른 두 폴더에서 같은 MSVC 14.44.35207로 빌드해 같은 해시가 나오는 것을 확인했다. 다른 Visual Studio 판이나 MSVC 버전은 확인하지 않았다. 컴파일러가 바뀌면 바이트도 바뀐다.
- 해시가 다르면 `package-wintainer.ps1`이 묶음을 만들지 않는다. 대개 Build Tools가 업데이트된 경우다.
- 의도한 변경이면 `layer-inputs.json`의 `dbiboot_sha256`과 이유를 고친다.
- 시험용 묶음만 `-NewLayer`로 한 번 허용한다. `manifest.json`에 `dbiboot_pinned=false`로 남는다.

게스트 에이전트(`WorkspaceAgent.exe` 등)는 레이어 밖이라 바꿔도 새 레이어가 생기지 않는다.

## 실험실

VM을 실제로 켜고 지우는 시험, 디버거, 플랫폼 기능을 바꾸는 시험은 평소 쓰는 PC가 아니라 중첩 Hyper-V VM(실험실)에서 먼저 한다.

1. 실험실 VM에 Windows 11과 Windows Sandbox 기능을 켠다(중첩 가상화 허용: `Set-VMProcessor -ExposeVirtualizationExtensions $true`).
2. 파괴적인 시험 전에는 체크포인트를 만든다.
3. 실험실 수치(시간, 메모리)는 중첩 환경 값이다. 실제 PC 성능으로 옮기지 않는다.

`src/lab/`의 도구(`LayerProbe`, `HvListen`, `WorkspaceSmoke` 등)는 이런 실험을 위한 것이며 배포 묶음에 넣지 않는다.

## 코드 규칙

- **C++**: C++20, 경고는 오류다. Win32·HCS 핸들과 비동기 작업의 수명은 RAII로 묶는다. 실패하면 만든 자원만 역순으로 해제한다. UTF-8(JSON, 로그)과 UTF-16(Win32 API) 변환은 경계에서 한 번만 한다.
- **JSON 계약**: 출력 형식을 바꾸면 `schemas/`와 시험을 같이 바꾼다.
- **PowerShell**: Windows PowerShell 5.1 기준이다. 한글이 든 스크립트는 UTF-8 BOM과 CRLF로 저장한다. BOM이 없으면 5.1이 시스템 코드 페이지로 읽어 한글이 깨진다.
- **사용자 메시지**: 실행기 메시지는 한국어와 English를 함께 적는다(`L '한국어' 'English'`). 코드 주석과 식별자는 영어다.
- **문서**: `README.md`는 English이고 한국어판은 `README.ko.md`다. README를 고칠 때는 둘을 같이 고친다. `docs/`의 문서는 한국어이고, 일부 문서의 English 판이 `docs/en/`에 있다(시작하기, 쓰는 법과 예, 명령, AI 도구 연결, 보안 모델, 문제 해결). `SECURITY.md`와 `CONTRIBUTING.md`는 English이고 한국어판은 `SECURITY.ko.md`, `CONTRIBUTING.ko.md`다. 한쪽을 고치면 다른 쪽도 같이 고친다.
- **기록 번호**: 주석·계약·프로파일의 `D-…`, `I-…` 번호와 `research/raw/…` 경로는 만든 사람의 개발 기록을 가리킨다. 그 기록은 이 저장소에 없다([기여 안내](../CONTRIBUTING.ko.md#주석의-기록-번호)).
- **줄 끝**: 저장소는 줄 끝을 바꾸지 않는다(`.gitattributes`의 `-text`). 파일을 저장한 그대로 둔다.

## 플랫폼 계약을 바꿀 때

`profiles/`와 `contracts/`는 실제 관측에서 나온다. 손으로 `verified`를 쓰지 않는다.

```powershell
dbictl profile generate --out NEW.json     # 이 PC의 프로파일
dbictl profile refresh                     # 새 빌드면 profiles.local\ 에 추가
dbictl image plan --json                   # 막는 이유와 계약 대조 결과
```
