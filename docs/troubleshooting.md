[English](en/troubleshooting.md) | 한국어

# 문제 해결

자세한 상태는 `wintainer inspect <VM>`(JSON)과 `wintainer logs <VM>`으로 본다.

## 시작이 거부된다

| 메시지·코드 | 원인 | 해결 |
|---|---|---|
| `관리자 PowerShell에서 실행하세요` | 관리자 권한이 아니다 | 관리자 권한 PowerShell에서 다시 실행한다 |
| `시험 단계라 동의가 필요한데, 동의 없이 실행됐습니다` | 동의를 껐다(`config trial off`) | `wintainer config trial on` 또는 명령에 `--trial` |
| 모아 보기 창의 '새 VM'이 10초쯤 뒤 실패한다 | 동의를 끈 채 창을 열었다 | 창을 닫고 `wintainer gui --trial`로 다시 연다. 또는 `wintainer config trial on` |
| `profile_stale`, `unsupported_host_profile` | Windows가 업데이트되었거나 프로파일이 없는 빌드다 | `wintainer run --trial`(자동 검증) 또는 `wintainer qualify` |
| `file_identity_mismatch`, `environment_drift` | servicing 파일이나 구성이 바뀌었다 | 위와 같다 |
| 재부팅 대기 | 업데이트가 재부팅을 기다린다 | PC를 다시 시작한 뒤 실행한다 |
| Windows Sandbox 실행 중 | 사용자 Sandbox가 같은 플랫폼을 쓰고 있다. Sandbox를 끈 뒤에도 그 오류 창이 열려 있으면 실행 중으로 본다 | Sandbox와 그 창을 닫은 뒤 실행한다 |

## Windows Sandbox 창이 "원격 환경이 로그오프되고 있습니다"로 닫힌다

Wintainer의 바탕화면 VM이 켜져 있다. 로그온된 바탕화면은 PC당 하나라서 Sandbox가 로그온하지 못한다. 그 VM을 끄고(`wintainer stop <VM>`) 오류 창을 닫은 뒤 Sandbox를 다시 연다. Sandbox와 함께 쓸 Wintainer VM은 프로그램 창(`run --program`)으로 켠다. [플랫폼 지원](platform-support.md#windows-sandbox와-같이-쓰기)

## 처음 시작이 오래 걸린다

이 빌드에서 처음이면 검증(`qualify`)과 레이어 준비가 함께 돈다. 10분 넘게 걸릴 수 있다. 다음부터는 같은 레이어를 재사용한다. 레이어 준비는 최대 1시간, VM 켜기는 최대 10분의 시간 예산이 따로 있다.

## `screenshot`이 `input_desktop_not_default`로 실패한다

로그인된 바탕화면이 없는 VM이다(`--no-desktop`, `--program`이거나, 다른 VM이 바탕화면을 쓰는 중). 2026-11-17 판부터 `wintainer screenshot`은 이런 VM에서 떠 있는 창들을 한 장으로 그려 저장한다. 그 전 판이거나 `dbictl`로 화면 전체를 직접 찍을 때 이 오류가 난다. 다음 중 하나를 한다.

- 창 하나만 찍기(2026-12-03 판부터): `wintainer windows <VM>`으로 창의 HWND를 보고 `wintainer screenshot <VM> --window <HWND> -o 창.png`.
- 창 지정 캡처: `dbictl workspace control --root <root> --id <ID> --action windows.json`(`{"cmd":"windows"}`)으로 창을 찾고, `{"cmd":"capture","hwnd":…,"pid":…}`로 찍는다.
- 바탕화면 VM으로 바꾸기: 바탕화면을 쓰는 VM을 끄고 `wintainer desktop <VM>`.

## 진짜 바탕화면이 안 뜬다

- 바탕화면은 PC에 하나다. 다른 VM이 쓰고 있으면 그 VM을 끈다.
- `run` 뒤 약 1분이 걸린다.
- 실행기가 남긴 바탕화면 기록(`<root>.launcher\desktop-*.json`)의 `logon.error`를 본다.
  - `console_logon_logon_timeout`처럼 결과가 확실하지 않은 실패에서는, 다른 VM이 로그온하지 않도록 바탕화면 자리를 그 VM이 계속 쥔다(`claim_kept`). 그 VM에 `wintainer desktop`을 다시 하거나 그 VM을 끈다.
  - `cleanup_incomplete: true`는 VM 안의 자동 로그온 설정을 다 되돌리지 못했다는 뜻이다. 그 VM은 끄고 버린다.
- PC를 재부팅하기 전에 켜 둔 VM의 기록은 다음 시작 때 건너뛴다. 그래도 막히면 `wintainer.ps1 cleanup`으로 끝난 VM을 본다.
- `viewer_initialization_failed`(Win32 1306)로 바로 거부되면, Windows 업데이트로 이 PC의 `C:\Windows\System32\oobe\UserOOBE.dll`이 Wintainer가 아는 것과 달라진 것이다. VM은 프로그램 창 보기로만 켜진다. `run`과 `qualify`가 그 이유를 말한다. 그 파일을 아는 새 판의 Wintainer로 바꾼 뒤 `wintainer qualify`를 한 번 실행한다. 바탕화면 검증이 실패로 기록된 뒤에는 `run`만으로 다시 시도하지 않는다.

## 재부팅 뒤 "끝난 작업 환경의 디스크가 남아 있다"

PC가 VM을 켠 채로 다시 시작되어 그 VM을 다시 켤 수 없다.

```powershell
.\wintainer.ps1 cleanup                 # 무엇이 남았는지 보기
.\wintainer.ps1 cleanup -Execute        # '삭제' 입력으로 지우기
.\wintainer.ps1 start -Trial -AutoDelete on   # 앞으로는 start가 묻지 않고 지우게 하기
```

- 커널 디버거로 켠 VM이었다면 호스트 대기 시간 값 두 개도 남아 있다. 같은 `cleanup -Execute`가 함께 되돌린다. [커널 디버거](kernel-debugging.md#pc가-다시-시작됐을-때)
- `storage_base_unexpected`로 거절되면 이 문제를 고치기 전 판이다([변경 기록](../CHANGELOG.md) 2026-11-17). 그 판은 PC가 다시 시작된 뒤에 켠 VM의 디스크를 지우지 못한다. 새 판으로 바꾼 뒤 다시 한다.

## Windows 누적 업데이트가 0x8000ffff로 실패한다

이 PC에 컨테이너 레이어가 둘 이상 있으면 누적 업데이트가 설치되지 않는다. `wintainer images`가 레이어 수와 주인을 보여 준다.

```powershell
wintainer images            # 레이어 수 보기
wintainer yield             # 치울 이미지 보기
wintainer yield -Execute    # 확인을 받고 이 작업 폴더의 이미지를 모두 치우기
```

업데이트를 설치하고 재부팅한 뒤 다음 `run`이 이미지를 다시 준비한다. [플랫폼 지원](platform-support.md#누적-업데이트와-레이어)

Wintainer가 이 일을 스스로 하게 할 수도 있다. 첫 `run` 뒤에 한 번 나오는 질문에 '예'로 답하거나 `wintainer config autoclean on`으로 켠다. 사람이 정하기 전에는 꺼져 있어 알려 주기만 한다.

- 질문의 '예'는 이 Windows 빌드와 앞으로의 Windows 빌드에 적용된다. 그 뒤로는 지울 때 다시 묻지 않는다.
- '아니오', '아니요', 'no'는 모두 거절이다. 답은 질문에 적힌 Windows 빌드와 함께 기록된다.
- 나중에 바꾸려면 `wintainer config autoclean on|off`를 쓴다.

## 공유한 폴더에서 프로그램이 안 뜬다

VS Code 같은 Node 기반 프로그램은 VSMB 경로(`\\?\VMSMB\…`)를 풀지 못한다(`lstat 'C:\??'`). 공유가 받은 드라이브 문자나 바탕화면 링크(드라이브 문자를 가리킴)로 실행한다.

```powershell
wintainer run --name 코드 -v "C:\Users\<나>\AppData\Local\Programs\Microsoft VS Code" -d
wintainer exec 코드 "C:\Users\Public\Desktop\Microsoft VS Code\Code.exe"   # 또는 "Z:\Code.exe"
```

VS Code 같은 창 프로그램은 `exec`가 시작만 하고 pid를 알려 준다. 끝날 때까지 기다리게 하려면 `--wait`를 붙인다.

## 브라우저가 뜨지 않는다

VM 이미지 안의 Edge는 Store 패키지 등록이 끝나지 않아 쓸 수 없다. 이 PC의 Edge 설치 폴더를 읽기 전용으로 붙여 실행한다.

```powershell
wintainer run --name web -v "C:\Program Files (x86)\Microsoft\Edge\Application" --network proxy --allow ko.wikipedia.org,upload.wikimedia.org -d
wintainer exec web Z:\msedge.exe --allow-run-as-system --do-not-de-elevate --no-first-run --user-data-dir=C:\edge-profile https://ko.wikipedia.org
```

- `exec`는 VM 안에서 SYSTEM 계정으로 프로그램을 띄운다. Edge는 SYSTEM 실행을 막으므로 `--allow-run-as-system`이 필요하다.
- 관리자로 시작한 Edge는 일반 권한으로 자기를 다시 띄우려 한다. 바탕화면 없는 VM에는 그 재실행을 받을 탐색기가 없어 그냥 끝난다. 그래서 `--do-not-de-elevate`를 붙인다.
- 두 스위치가 없으면 Edge는 창도 프로필도 만들지 않고 종료 코드 0으로 끝난다.
- `--user-data-dir`는 VM 안 경로로 둔다. 이 PC의 Edge 사용자 프로필은 붙이지 않는다.
- 붙여 둔 동안에는 이 PC의 Edge 자동 업데이트가 미뤄질 수 있다(공유가 그 폴더를 잡고 있다). VM을 끄면 풀린다.
- 허용 목록 밖 주소(`edge.microsoft.com`, `www.bing.com` 등)는 거부되고 `egress.jsonl`에 남는다.

## 메모장이 없다

VM 이미지에는 메모장이 없다. `--app notepad`로 켜거나 켜진 VM에 `wintainer mount <VM> --app notepad`로 붙인다.

## 새로 켠 VM에서 첫 클릭이 엉뚱한 것을 연다

로그온 직후의 바탕화면에는 시작 메뉴나 알림 창이 떠 있을 수 있다. 그 위로 보낸 `click`은 창이 아니라 그 메뉴의 항목(예: 파일 탐색기)에 들어간다(실험실 2026-12-03: 콘솔 창 가운데를 눌렀는데 파일 탐색기가 열렸다. 원인은 추정이다).

- 클릭하기 전에 `wintainer key <VM> esc`를 한 번 보낸다. 그 뒤에는 같은 클릭이 창을 활성화했고 `type`과 `key enter`가 그 창에 들어갔다.
- AI 도구라면 누르기 전에 `screenshot`으로 화면을 먼저 본다.
- 초점과 상관없이 창 하나에 보내려면 `--window HWND`를 쓴다.

## `exec`가 출력을 보여 주지 않는다

- **다른 버전의 Wintainer로 켠 VM이다.** `이 VM은 다른 버전으로 켠 것이라 이 명령을 모릅니다. VM을 끄고 새로 켜세요.`라고 나오고 명령이 멈춘다. Wintainer를 바꾸기(업데이트) 전에 켠 VM이 그렇다. 출력과 종료 코드를 돌려주는 `exec`는 2026-12-03 판부터 있다. 남길 파일을 `:rw` 폴더로 옮긴 뒤 VM을 끄고(`wintainer stop <VM>`) 새로 켠다(`wintainer run ...`).
- **창(GUI) 프로그램이다.** `창 프로그램이라 시작만 했습니다(pid …)`라고 나온다. 창 프로그램은 시작만 하는 것이 정상이다. 시작만 한 프로그램의 출력은 보관하지 않는다. 끝날 때까지 기다리려면 `--wait`를 붙인다.
- **`-d`를 붙였다.** `-d`는 기다리지 않고 VM 바탕화면에 띄우기만 한다. 출력을 받으려면 뺀다.
- **글자가 깨진다.** 출력은 기본으로 콘솔 코드 페이지(`oem`)로 읽는다. UTF-8로 쓰는 프로그램이면 `--encoding utf8`을 붙인다.
- **출력 앞부분이 빠졌다.** 프로그램이 읽어 가는 것보다 빨리 약 4 MB 넘게 쓰면 아직 읽지 않은 것 가운데 가장 오래된 출력을 잃는다. 명령이 몇 바이트를 잃었는지 말해 준다. 출력이 많으면 VM 안에서 파일로 받아 `cp`로 꺼낸다.

## `exec`가 124, 125, 127로 끝난다

`exec`는 보통 실행한 프로그램의 종료 코드로 끝난다. 아래 셋은 `exec` 자신이 낸다.

| 종료 코드 | 원인 | 해결 |
|---|---|---|
| 124 | `--timeout`으로 준 시간이 지나 프로그램과 그 프로그램이 시작한 것을 끝냈다 | 시간을 늘린다. 창을 띄우거나 입력을 기다려 끝나지 않는 프로그램인지도 본다(입력은 줄 수 없다) |
| 125 | VM에 요청하지 못했다(VM이 꺼져 있다, VM이 답하지 않는다 등) | 함께 나온 메시지를 본다. `wintainer ps`로 VM이 켜져 있는지 확인한 뒤 다시 한다 |
| 127 | VM이 그 프로그램을 시작하지 못했다(경로가 틀렸거나 VM에 없는 프로그램) | 메시지의 Windows 오류를 보고 VM 안 경로를 확인한다. 이 PC의 프로그램은 폴더를 붙인 뒤 그 드라이브 문자로 실행한다 |

## `cp`가 거부되거나 "링크"라고 한다

| 메시지 | 원인 | 해결 |
|---|---|---|
| `이 PC에 그 경로가 없습니다` | 넣을 파일·폴더의 경로가 틀렸다 | 경로를 확인한다 |
| `받을 폴더가 이 PC에 없습니다` | 꺼낼 때 이 PC 쪽의 받을 폴더가 없다 | 폴더를 먼저 만든다 |
| `이 경로는 cp 에 쓰지 않습니다(…): 이 PC의 전체 경로(예: C:\자료\in.csv)만 됩니다` | 이 PC 쪽 경로가 로컬 전체 경로가 아니다(네트워크 경로 등) | 드라이브 문자로 시작하는 전체 경로를 쓴다 |
| `이 경로는 cp 에 쓰지 않습니다(…): 드라이브 루트는 쓰지 않습니다` | 이 PC 쪽에 드라이브 루트(`C:\`)를 적었다 | 그 아래의 폴더를 적는다 |
| `이 경로는 cp 에 쓰지 않습니다(…): 이 PC의 디스크에 있는 경로만 됩니다(…)` | 이 PC 쪽에 네트워크 드라이브의 문자나 `subst`로 폴더에 붙인 드라이브 문자를 적었다. 없는 드라이브 문자를 적어도 나온다 | 그 폴더의 실제 경로(예: `C:\자료\out`)를 적는다 |
| `받을 자리에 링크가 있어 복사를 멈췄습니다: …` | 받을 폴더 안에 정션이나 심볼릭 링크가 이미 있다 | 링크가 없는 폴더로 받는다 |
| `이 경로는 cp 에 쓰지 않습니다(…): 보호된 폴더와 겹칩니다(…)` | 이 PC 쪽 경로가 Wintainer의 작업 폴더나 실행기 폴더와 겹친다. 받는 쪽이면 Windows, ProgramData, Wintainer를 실행하는 폴더와 겹쳐도 그렇다. 그 폴더이거나, 그 폴더를 품고 있거나, 그 폴더 안에 있는 경로다 | 겹치지 않는 작업용 폴더를 쓴다 |
| `VM 안 경로에 . 이나 .. 은 쓰지 않습니다` | VM 안 경로에 `.`이나 `..` 부분이 있다(넣을 때든 꺼낼 때든) | 그 부분 없이 전체 경로를 적는다 |
| `VM 안 경로의 마지막 이름으로 받을 이름을 정할 수 없습니다(파일·폴더 이름으로 끝나야 합니다)` | 이미 있는 폴더로 꺼내는데 VM 안 경로가 이름으로 쓸 수 없는 글로 끝난다 | VM 안 경로를 진짜 파일·폴더 이름까지 적는다 |
| `받을 자리가 링크(정션, 심볼릭 링크)를 거칩니다(쓰지 않음)` | 이 PC에서 받을 자리로 가는 길의 폴더가 정션이나 심볼릭 링크다 | 링크가 가리키는 실제 폴더를 적는다 |
| `받을 자리가 링크입니다(쓰지 않음)` | 이 PC의 받을 자리에 같은 이름의 링크가 이미 있다 | 다른 이름이나 다른 폴더로 받는다 |
| `받을 자리에 같은 이름의 폴더가 있습니다`, `받을 자리에 같은 이름의 파일이 있습니다` | 파일을 받는데 그 이름의 폴더가 있다(또는 그 반대다) | 다른 이름으로 받거나 그것을 먼저 치운다 |
| `이 VM의 다른 cp 가 끝나지 않았습니다` | 한 VM에서 `cp`는 한 번에 하나만 한다 | 앞선 `cp`가 끝난 뒤 다시 한다 |
| `이 VM은 다른 버전으로 켠 것이라 이 명령을 모릅니다. VM을 끄고 새로 켜세요.` (또는 `이 VM의 에이전트는 이 명령을 모릅니다`) | 다른 버전의 Wintainer로 켠 VM이다(Wintainer를 바꾸기 전에 켠 VM) | VM을 끄고 새로 켠다 |
| 결과 끝의 `(링크 N개는 건너뜀)` | 복사한 폴더 안에 링크(정션, 심볼릭 링크)가 있었다. VM 안의 에이전트가 건너뛴 수이고, 대개 VM에서 꺼낼 때 나온다. 오류가 아니다. 링크는 복사하지도 따라가지도 않는다 | 링크가 가리키는 내용이 필요하면 그 실제 폴더를 따로 `cp`한다 |
| `VM이 남긴 것에 링크가 있어 받지 않았습니다`, `VM이 남긴 것이 링크라 받지 않았습니다`, `링크가 있어 복사를 멈췄습니다` | VM에서 나온 것에 링크가 있었다. 전송 폴더 밖으로 옮긴 뒤의 검사나, 받을 자리로 복사하는 도중의 검사가 막았다 | 받지 않은 것이 맞는 동작이다. 다시 `cp`해 본다 |
| `VM 안 복사가 끝나지 못했습니다(…)` | VM 안 경로가 없거나, 그 경로 자체가 링크이거나, 폴더를 자기 자신 안으로 복사하려 했거나, VM 안에서 읽거나 쓸 수 없다 | 메시지의 Windows 오류와 경로를 본다 |

이미 있는 파일은 묻지 않고 바꿔 쓴다. 받은 파일은 보통 파일이고, VM이 붙인 숨김·시스템 표시는 옮기지 않는다.

`<VM>:<경로>`에서 `<VM>` 자리는 두 글자 이상이어야 한다. 한 글자면 이 PC의 드라이브 문자(`C:\…`)로 읽는다.

## MCP 도구가 "관리자 PowerShell" 안내로만 답한다

AI 도구에서 `vm_list` 같은 도구를 불러도 `Run this in an administrator PowerShell`(서버를 `WINTAINER_LANG=ko`로 시작했으면 `관리자 PowerShell에서 실행하세요`)만 돌아온다. AI 도구가 관리자 권한 없이 시작됐다. MCP 서버의 권한은 그것을 시작한 도구의 권한과 똑같고, Wintainer는 관리자 권한을 요구한다. AI 도구를 끝내고 **관리자 터미널에서** 다시 시작한다. [AI 도구 연결(MCP)](mcp.md)

## MCP 도구가 이 PC의 경로를 거부한다

`vm_copy_to`, `vm_copy_from`, `vm_mount`, `vm_run`의 붙이기는 서버를 등록할 때 `-AllowHostPath`로 적어 준 폴더 안의 경로만 받는다.

| 원인 | 해결 |
|---|---|
| 서버를 `-AllowHostPath` 없이 등록했다. 이때는 이 PC의 경로를 모두 거부한다 | 등록한 인자 끝에 `-AllowHostPath C:\work`처럼 폴더를 적고 AI 도구를 다시 시작한다. 여러 폴더는 `;`로 나눈다. 환경 변수 `WINTAINER_MCP_ALLOW_HOST_PATH`로도 줄 수 있다 |
| `-AllowHostPath`에 드라이브 루트(`C:\`)나 네트워크 경로를 적었다. 이런 값은 무시한다 | 폴더의 전체 경로를 적는다(예: `C:\work`) |
| `-AllowHostPath`에 Windows, ProgramData, Program Files, 서버 자신의 폴더와 겹치는 폴더를 적었다(그 폴더이거나, 그 폴더를 품고 있거나, 그 폴더 안에 있는 폴더). 이런 값도 무시한다 | 따로 만든 작업용 폴더를 적는다 |
| 경로가 적어 준 폴더 밖이다 | 파일을 그 폴더 안으로 옮기거나, 그 폴더를 `-AllowHostPath`에 더한다 |
| 경로가 링크(정션, 심볼릭 링크)를 거친다 | 링크를 거치지 않는 실제 경로를 쓴다 |

이 규칙은 일부러 둔 것이다. 서버가 관리자 권한으로 돌기 때문에, 사람이 이름을 적어 준 폴더 말고는 이 PC의 어떤 것도 AI에게 열지 않는다. [보안 모델](security-model.md#mcp-서버)

## MCP 도구가 값을 거부하거나 시간 안에 끝나지 않는다

MCP 서버가 내는 메시지는 English다.

| 메시지 | 원인 | 해결 |
|---|---|---|
| `vm must be a VM name or the start of an ID as vm_list shows them …` | `vm` 값이 옵션이나 경로로 읽힐 수 있다. `-`로 시작하거나 `\ / : * ? " < > \|` 가운데 하나가 들었다 | `vm_list`가 보여 주는 이름이나 ID 앞부분을 쓴다 |
| `vm_path must be a full path in the VM …`, `vm_path must not contain . or .. parts` | `vm_path`가 VM 안 전체 경로가 아니거나 `.`·`..` 부분이 있다 | `C:\Users\Public\in.csv`처럼 VM 안 전체 경로를 쓴다 |
| `keys is one key or keys joined by + (letters and digits only) …` | `keys`에 글자·숫자·`+`가 아닌 것이 있다 | `ctrl+s`, `enter`처럼 쓴다 |
| `window must be HWND or HWND:PID from vm_windows` | `window`가 숫자(HWND 또는 HWND:PID)가 아니다 | `vm_windows`가 보여 주는 값을 쓴다 |
| `N VM(s) already run and this server starts no more than M (-MaxVms). Stop one first.` | 켜진 VM이 `-MaxVms`(기본 4)개에 이르렀다 | VM을 하나 끈다. 더 필요하면 서버를 등록한 인자에 `-MaxVms N`을 적는다 |
| `This call carries too much text for one request (about 20000 characters at most). Send it in parts.` | 한 번의 호출에 실은 글이 너무 길다 | 나눠서 보낸다 |
| `The command line did not end within N s and was ended in the middle of its work, …` | 도구의 시간 제한이 지나 서버가 기다리기를 멈추고 명령줄을 끝냈다. 서버가 VM을 끄지는 않는다. 그 요청이 실행됐는지는 알 수 없고, 시작된 일(켜는 중인 VM, VM 안의 프로그램, 복사)은 계속되고 있을 수 있다 | `vm_list`로 상태를 본 뒤 다시 한다 |

시간 제한은 [AI 도구 연결(MCP)](mcp.md#시간-제한)에 있다.

## 내려받은 zip에 SmartScreen이 경고한다

프로그램에는 코드 서명이 없다. 그래서 내려받은 zip을 풀어 실행하면 Windows SmartScreen이 경고할 수 있다. 다음 중 하나를 한다.

- 풀기 전에 zip의 속성 창에서 '차단 해제'를 한다. 받은 zip이 맞는지는 옆의 `.zip.sha256`과 `Get-FileHash <zip> -Algorithm SHA256`의 결과를 견주어 본다.
- 소스에서 직접 빌드한다. [시작하기](getting-started.md)

zip은 자기 폴더에 푼다. Program Files나 Windows 아래에는 풀지 않는다.

## 시험(ctest)에서 `owned_workspace_and_real_ipc`가 실패한다

다른 Wintainer VM이 켜져 있으면 그 broker가 창 자리를 쥐고 있어 실패한다. VM을 끄고 다시 돌린다.

## 커널 디버그 VM이 안 꺼진다

디버거에 멈춘 VM은 몇 분 걸린다. `kd` 프롬프트에 멈춰 있으면 먼저 `g`로 이어 준 뒤 기다린다. 강제로 끄면 호스트의 무한 대기 값이 남을 수 있다. [커널 디버거](kernel-debugging.md#호스트-영향)

## 이슈로 알릴 때

[버그 신고 양식](../.github/ISSUE_TEMPLATE/bug_report.md)에 Windows 빌드(`winver`), 묶음의 `manifest.json`의 빌드 정보, 실행한 명령과 출력, `wintainer inspect` 결과를 넣는다. 사용자 이름이나 경로가 드러나면 가린다.
