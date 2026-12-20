[English](en/mcp.md) | 한국어

# AI 도구 연결(MCP)

`wintainer-mcp.ps1`은 stdio MCP 서버다. MCP(Model Context Protocol)를 쓰는 AI 도구에 등록하면, 그 도구가 Wintainer VM을 켜고, 그 안에서 프로그램을 실행하고, 화면을 보고 클릭·입력하고, 파일을 넣고 꺼낸다.

> [!NOTE]
> 2026-12-03에 생긴 기능이다. 단위 시험(`launcher-mcp-offline-tests`)과, 실험실 VM에서 스크립트로 짠 클라이언트로 부르는 확인(목록, `vm_exec`, 스크린샷, 복사, 거부)까지 했다. 2026-12-08에 실제 AI 도구(Claude Code 2.1.339)를 서버에 붙여 봤다. 명령줄 자리에는 대역을 두었다. 도구 17개를 읽었고, 그중 11개를 불렀고, 돌려받은 스크린샷의 글자를 읽었고, `-AllowHostPath` 밖의 경로는 거부당했다. 같은 날 밤에는 실험실에서 Claude Code가 서버를 거쳐 실제 VM을 다뤘다. VM을 켜고 데스크톱을 기다렸고, 프로그램을 실행했고, 스크린샷을 봤고(첫 장에서 시작 메뉴가 콘솔 창을 가리고 있어 Esc를 누르고 다시 봤다), 클릭하고 명령을 타자하고 Enter를 눌렀고, 그 명령이 만든 파일을 허용 폴더로 꺼냈고, `-AllowHostPath` 밖의 경로는 거부당했고, VM을 껐다. 이 시험에서 AI 도구는 서버와 다른 컴퓨터에 있었고, 작은 중계 프로그램이 서버의 표준 입출력에 이어 주었다. 다른 MCP 클라이언트로는 해 보지 않았다.

> [!WARNING]
> 이 서버는 관리자 권한으로 시작한 AI 도구에서만 동작한다. 그러면 그 도구의 모든 도구가 관리자 권한으로 돈다. 등록하기 전에 [남는 위험](#남는-위험)을 읽는다. 관리자 권한으로 돌리고 싶지 않은 AI 도구에는 이 서버를 등록하지 않는다.

## 무엇인가

- AI 도구가 표준 입출력(stdio)으로 이 서버와 말한다.
- 서버는 옆에 있는 `wintainer.ps1`을 `--json`으로 실행하고 그 결과를 돌려준다. 하는 일은 그것뿐이다. 다른 MCP 제품에 기대지 않는다.
- 묶음 폴더에는 `wintainer-mcp.ps1`과 `wintainer-mcp.cmd`가 있다. 개발 트리에서는 `scripts\wintainer-mcp.ps1`이다.

## 등록

AI 도구의 MCP 서버 설정에 다음을 적는다.

| 항목 | 값 |
|---|---|
| 명령 | `powershell.exe` |
| 인자 | `-NoProfile -ExecutionPolicy Bypass -File <폴더>\wintainer-mcp.ps1 -AllowHostPath C:\work` |

`<폴더>`는 `wintainer-mcp.ps1`이 있는 폴더(묶음 폴더)다. `C:\work`는 AI에게 열어 줄 이 PC의 폴더다([아래](#이-pc의-경로--allowhostpath)).

Claude Code에서는 예를 들어 이렇게 등록한다.

```powershell
claude mcp add wintainer '--' powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\path\to\wintainer-mcp.ps1 -AllowHostPath C:\work
```

`--`는 따옴표로 묶어 둔다. `claude`가 스크립트이면(npm으로 설치한 경우) PowerShell이 따옴표 없는 `--`를 지워서 `unknown option '-NoProfile'` 오류로 실패한다. 따옴표로 묶으면 두 설치 방식 모두에서 된다(2026-12-08, Claude Code 2.1.339로 확인).

이것은 한 가지 예다. 다른 MCP 클라이언트는 같은 명령과 인자를 자기 설정에 적는다.

### 서버 옵션

| 옵션 | 뜻 |
|---|---|
| `-AllowHostPath 폴더[;폴더...]` | AI에게 열어 줄 이 PC의 폴더. 빼면 이 PC의 경로를 모두 거부한다. [아래](#이-pc의-경로--allowhostpath) |
| `-AllowKeptRemove` | 보관 VM을 디스크까지 지우는 도구 `vm_remove`를 내놓는다. 이 옵션이 없으면 서버에 그 도구가 없고, 보관 VM은 사람이 지운다(`wintainer rm <이름>`) |
| `-MaxVms N` | 켜진 VM이 N개에 이르면 `vm_run`과 `vm_start`가 VM을 켜지 않는다. 기본 4(1~64). VM마다 이 PC의 메모리를 쓰기 때문이다 |
| `-MaxMemoryGb N` | `vm_run`이 VM 하나에 줄 수 있는 메모리의 최대(GB). 기본 128(1~128). 4보다 작게 주면, 메모리를 따로 정하지 않은 VM도 4GB 대신 이 값으로 켠다 |
| `-MaxOutputChars N` | `vm_exec`가 돌려주는 표준 출력과 표준 오류 각각의 최대 글자 수. 기본 60000. 더 길면 가운데를 잘라 낸다 |
| `-ExecDefaultSeconds N` | `vm_exec`가 시간을 따로 받지 않았을 때 프로그램에 주는 시간(초). 기본 120 |
| `-ExecMaxSeconds N` | `vm_exec`에 요청할 수 있는 가장 긴 시간(초). 기본 3600(최대 86400) |
| `-RunLimitSeconds N` 등 | 도구별 시간 제한(초). [아래 표](#시간-제한) |

제한값은 서버를 등록하는 사람이 정한다. AI 도구는 이 값을 바꿀 수 없고, 도구 설명과 서버 안내문에서 지금 값을 읽는다. 예:

```powershell
claude mcp add wintainer '--' powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\path\to\wintainer-mcp.ps1 -AllowHostPath C:\work -MaxVms 2 -MaxMemoryGb 8 -ExecMaxSeconds 600 -RunLimitSeconds 1800
```

## 관리자 권한

**AI 도구를 관리자 터미널에서 시작한다.**

- Wintainer 자체가 관리자 권한을 요구한다.
- 서버의 권한은 그것을 시작한 도구의 권한과 똑같다. 서버가 스스로 권한을 올리지 않는다.
- 관리자 권한 없이 시작한 도구에서는 모든 도구 호출이 명령줄의 안내문("관리자 PowerShell에서 실행하세요"에 해당하는 말)으로만 답한다.
- AI 도구를 관리자로 시작하면 이 서버만이 아니라 그 도구의 모든 도구가 관리자 권한으로 돈다([남는 위험](#남는-위험)).

## 이 PC의 경로: -AllowHostPath

이 PC의 경로를 받는 도구는 `-AllowHostPath`로 적어 준 폴더 안에서만 동작한다.

- 해당하는 도구: `vm_copy_to`, `vm_copy_from`, `vm_mount`, 그리고 `vm_run`의 붙이기(mounts).
- `-AllowHostPath`를 적지 않으면 이 도구들은 이 PC의 경로를 모두 거부한다.
- 적어 준 폴더 밖의 경로는 거부한다.
- 링크(정션, 심볼릭 링크)를 거치는 경로는 거부한다.
- 여러 폴더는 `;`로 나눈다. 환경 변수 `WINTAINER_MCP_ALLOW_HOST_PATH`로도 줄 수 있다.
- 폴더는 전체 경로로 적는다. 드라이브 루트(`C:\`)나 네트워크 경로는 받지 않고 무시한다.
- Windows, ProgramData, Program Files, 서버 자신의 폴더와 겹치는 값도 무시한다. 그 폴더이거나, 그 폴더를 품고 있거나, 그 폴더 안에 있는 값이 모두 해당된다.

```text
-AllowHostPath C:\work
-AllowHostPath C:\work;D:\data
```

PowerShell에 직접 입력할 때(위의 `claude mcp add` 같은 경우)는 `;`가 든 값을 따옴표로 묶는다: `-AllowHostPath "C:\work;D:\data"`.

이유: 서버는 관리자 권한으로 돈다. 그래서 사람이 이름을 적어 준 폴더 말고는 이 PC의 어떤 것도 AI에게 열지 않는다. AI가 일하는 곳은 VM이다.

적어 준 폴더는 AI가 쓸 수 있는 곳이 된다. AI는 그 안의 파일을 VM으로 가져갈 수 있고, VM에서 꺼낸 것을 그 안에 둘 수 있다. 작업용 폴더만 적는다.

## 도구

도구는 18개이고, 서버를 `-AllowKeptRemove`로 띄우면 19개다. 각각 같은 일을 하는 `wintainer` 명령이 있다([명령](cli.md)).

| 도구 | 하는 일 | 같은 명령 |
|---|---|---|
| `vm_list` | VM 목록 | `ps` |
| `vm_run` | 새 VM을 켠다. 기본으로 이 PC에 창을 열지 않는다. 켜진 VM이 `-MaxVms`개에 이르면 켜지 않는다. VM이 켜지면 바로 답하고, 답의 `desktop`이 바탕화면 상태를 알려 준다([아래](#vm_run의-답과-바탕화면)) | `run` |
| `vm_start` | 보관 VM을 다시 켠다. `vm_run`에 `keep: true`를 줘서 만든 뒤 꺼 둔 VM이다. 자기 디스크로 켜진다. `keep`을 뺀 `vm_run`의 인자를 받고, 답도 같다 | `start` |
| `vm_stop` | VM을 끈다. VM 안의 것은 사라진다. 보관 VM은 종료만 되고 디스크가 남는다 | `stop` |
| `vm_remove` | `-AllowKeptRemove`가 있을 때만. 꺼진 보관 VM을 디스크까지 지운다. 보관 VM의 이름이 아니면 거부한다 | `rm` |
| `vm_exec` | VM 안에서 프로그램을 실행하고 종료 코드와 출력을 돌려준다. 기본 시간 제한은 120초다(최대 3600초, 서버 옵션으로 바꿀 수 있다) | `exec` |
| `vm_screenshot` | VM 화면(또는 창 하나)을 찍어 그림으로 돌려준다 | `screenshot` |
| `vm_windows` | 창 목록(HWND, PID, 제목, 종류, 위치, 크기) | `windows` |
| `vm_click` | 클릭 | `click` |
| `vm_move` | 포인터 옮기기 | `move` |
| `vm_scroll` | 휠 돌리기 | `scroll` |
| `vm_drag` | 끌기 | `drag` |
| `vm_type` | 글 입력 | `type` |
| `vm_key` | 키 하나나 조합(`enter`, `ctrl+s`, `alt+f4` …). `win+l`은 거부한다 | `key` |
| `vm_clipboard_get` | VM 자신의 클립보드 읽기 | `clipboard get` |
| `vm_clipboard_set` | VM 자신의 클립보드에 글 넣기 | `clipboard set` |
| `vm_copy_to` | 이 PC의 파일·폴더를 VM에 넣는다. 허용한 폴더 안의 경로만 | `cp` |
| `vm_copy_from` | VM의 파일·폴더를 이 PC로 꺼낸다. 허용한 폴더 안의 경로만 | `cp` |
| `vm_mount` | 켜진 VM에 이 PC의 폴더·파일을 붙인다. 허용한 폴더 안의 경로만 | `mount` |

## 값 검사

호출자(모델)가 보낸 값은 PowerShell 코드가 되지 않는다. 서버가 실행하는 스크립트는 언제나 같은 글이고, 보낸 값은 데이터로 넘어가 명령줄의 인자가 된다. 그 위에 다음 검사를 한다.

| 값 | 규칙 |
|---|---|
| `vm` | VM 이름이나 ID 앞부분. 옵션이나 경로로 읽힐 수 있는 값은 거부한다: `-`로 시작하는 값, `\ / : * ? " < > \|` 가운데 하나가 든 값. 64자까지 |
| `vm_path` | VM 안 전체 경로(예: `C:\Users\Public\in.csv`). `.`이나 `..` 부분이 있으면 거부한다 |
| `name`(`vm_run`) | 새 VM의 이름. `vm`과 같은 규칙 |
| `name`(`keep: true`인 `vm_run`, `vm_start`, `vm_remove`) | 보관 VM의 이름. `a-z`, `0-9`, `-`, `_`로 1~32자이고 글자나 숫자로 시작한다 |
| `network_allow`(`vm_run`) | 호스트 이름(`github.com`, `*.example.org`, 뒤에 `:포트`를 붙일 수 있다) |
| `cwd`(`vm_exec`) | VM 안 전체 경로 |
| 클립보드 도구의 `vm` | 이름이 `get`이나 `set`인 VM은 거부한다. 명령줄에서 동작과 구별되지 않기 때문이다. ID 앞부분을 쓴다 |
| `keys` | 글자, 숫자, `+`만 |
| `window` | HWND 또는 HWND:PID(숫자) |
| 이 PC의 경로 | `-AllowHostPath`로 적어 준 폴더 안의 전체 경로. 링크를 거치면 거부한다 |

한 번의 호출에 실을 수 있는 글은 약 20000자까지다. 넘으면 나눠 보내라고 답한다.

## 시간 제한

도구마다 시간 제한이 있다. 그 시간이 지나면 서버가 기다리기를 멈추고, 명령줄과 그 명령줄이 이 PC에서 시작한 프로그램을 끝낸다. VM을 맡은 프로세스(broker)와 VM의 창은 끝내지 않는다. 서버가 시간 제한 때문에 VM을 끄는 일은 없다. 명령줄은 하던 일 도중에 끝나므로 그 요청이 실행됐는지는 알 수 없다. VM 쪽에서 이미 시작된 일(켜는 중인 VM, VM 안의 프로그램, 복사)은 계속되고 있을 수 있으니, 다시 하기 전에 `vm_list`로 상태를 본다.

| 도구 | 서버가 기다리는 시간(기본) | 바꾸는 서버 옵션 |
|---|---|---|
| `vm_run`, `vm_start` | 2시간(7200초). PC에서 처음 켤 때는 이미지를 준비하느라 오래 걸린다 | `-RunLimitSeconds` (60~86400) |
| `vm_copy_to`, `vm_copy_from` | 1시간(3600초) | `-CopyLimitSeconds` (30~86400) |
| `vm_exec` | 프로그램의 시간 제한(`timeout_seconds`, 기본 120초)에 3분을 더한 시간 | `-ExecDefaultSeconds`, `-ExecMaxSeconds` (1~86400) |
| `vm_stop`, `vm_remove` | 15분(900초) | `-StopLimitSeconds` (30~86400) |
| `vm_screenshot` | 5분(300초) | `-ScreenshotLimitSeconds` (10~86400) |
| `vm_mount` | 5분(300초) | `-MountLimitSeconds` (10~86400) |
| 그 밖의 도구(`vm_list`, `vm_windows`, 클릭·입력·클립보드) | 2분(120초) | `-ToolLimitSeconds` (5~86400) |

`-ExecDefaultSeconds`가 `-ExecMaxSeconds`보다 크면 둘 다 `-ExecMaxSeconds` 값으로 쓴다.

명령줄이 끝났는데 그 명령줄이 남겨 둔 프로그램(VM의 도우미)이 출력 통로를 잡고 있는 경우에도, 서버는 그 프로그램이 끝나기를 기다리지 않고 명령줄의 답으로 답한다(2026-12-08).

## vm_run의 답과 바탕화면

클라이언트가 진행 알림을 요청하면 `vm_run`과 `vm_start`는 먼저 시작 요청을 확인 중이라고 알린다. 첫 설치나 Windows 업데이트 뒤에는 호환성 검증에 15분 이상 걸릴 수 있다. 검증용 VM은 자동으로 종료되고, 검증이 통과한 뒤 요청한 VM이 시작된다.

바탕화면 검증 중에는 약 30초마다 경과 시간과 관찰 구간이 표시된다. 예를 들어 `00:30 / 12:00`은 12분 관찰 중 30초가 지났다는 뜻이다. 최종 시작 결과는 별도로 온다. 진행 알림은 클라이언트가 `_meta.progressToken`을 보낼 때만 전송되며, 같은 연결의 다른 요청은 앞선 요청이 끝날 때까지 기다린다.

진짜 바탕화면은 VM이 켜진 뒤 스스로 로그온해서 만들기 때문에 최대 1분쯤 걸리고, 답의 `desktop`이 그 상태를 알려 준다.

서버는 `resolution`으로 다른 크기를 주지 않으면 모든 VM의 화면을 1280x800으로 맞춘다(VM 자체 화면은 640x480이라 작업하기에 너무 작다). 크기는 로그온 뒤에 맞추므로, 크기가 있으면 `vm_run`과 `vm_start`는 바탕화면이 준비되고 화면 크기를 맞춘 뒤에 답한다. 크기가 없을 때만 VM이 켜지자마자 답하며, 명령줄이 그렇게 한다(`--resolution` 없는 `run`).

| `desktop` | 뜻 |
|---|---|
| `ready` | 바탕화면이 준비됐다 |
| `preparing` | 로그온이 진행 중이다. 그때까지 `vm_screenshot`은 떠 있는 창들을 한 장으로 그린 그림을 주고 그렇게 알려 준다 |
| `skipped` | 시도하지 않았다(다른 VM이 이 PC의 바탕화면을 쓰고 있거나, 사용자의 Windows Sandbox가 켜져 있다). `desktop_reason`에 이유가 있다 |
| `unavailable` | 이 Windows 빌드에서는 바탕화면을 쓸 수 없다(검증 결과) |
| `failed` | 로그온이 바탕화면을 만들지 못했다 |
| `none` | 바탕화면을 요청하지 않았다(`desktop: false`) |

`wait_desktop: true`는 바탕화면이 준비된 뒤에 답하라는 뜻이다(명령줄의 `run --wait-desktop`). 기본 크기 때문에 서버의 답은 이미 바탕화면을 기다린다.

## 알아 둘 것

- `vm_exec`로 실행한 프로그램은 VM 안에서 SYSTEM 계정으로 돈다. 입력(stdin)은 비어 있다. 콘솔 프로그램은 끝날 때까지 기다리고, 창 프로그램은 시작만 한다([exec](cli.md#exec)).
- `vm_exec`의 시간 제한을 따로 주지 않으면 120초다. 가장 길게는 3600초까지 줄 수 있다(두 값 모두 서버 옵션으로 바꿀 수 있다). 시간이 지나면 프로그램과 그 프로그램이 시작한 것을 끝낸다.
- `vm_exec`가 돌려주는 프로그램 출력과 오류 글에서는 제어 문자(이스케이프 시퀀스 등)와 글의 방향을 바꾸는 문자를 뺀다. JSON으로 돌려주는 값(창 제목, 클립보드)에서는 그런 문자가 `\uXXXX`로 적힌다.
- `vm_run`은 켜진 VM의 수를 셀 수 없으면 새 VM을 켜지 않는다(`-MaxVms`).
- `vm_run`은 기본으로 이 PC에 창을 열지 않는다. 사람이 보고 싶으면 `wintainer view <VM>`이나 `wintainer gui`로 연다.
- 좌표는 `vm_screenshot`이 돌려준 그림의 픽셀이다.
- VM 이미지에는 메모장·브라우저 같은 앱이 없다. 이 PC의 프로그램을 VM에서 쓰려면 그 폴더가 허용한 폴더 안에 있어야 한다(`vm_mount`, `vm_copy_to`).
- AI 도구에 가는 안내문은 기본으로 English다. 서버 프로세스에 환경 변수 `WINTAINER_LANG=ko`가 있으면 한국어다.
- 다른 버전의 Wintainer로 켠 VM에서는 `vm_exec`와 복사 도구가 "This VM was started by another version and does not know this command. Stop it and run a new one."으로 답한다. 그 VM을 끄고 새로 켠다.

## 남는 위험

위의 규칙으로도 없어지지 않는 위험이다. 등록하기 전에 읽는다.

- **관리자 권한은 이 서버만의 것이 아니다.** AI 도구를 관리자로 시작하면 그 도구의 모든 도구가 관리자 권한으로 돈다.
- **VM에서 오는 것은 모두 믿을 수 없는 글이다.** 프로그램 출력, 창 제목, 클립보드, 스크린샷의 내용이 모델에 간다(제어 문자만 뺀다). 그 안의 글이 모델을 조종하려 할 수 있다.
- **도구는 이 작업 폴더의 모든 VM에 듣는다.** 이 서버가 켠 VM만이 아니다. 사람이 손으로 켠 VM도 `vm_stop`으로 꺼지고(안의 내용은 사라진다), `vm_exec`와 복사 도구의 대상이 된다. 사람이 만든 보관 VM도 `vm_start`로 켜서 안을 바꿀 수 있다. `-AllowKeptRemove`를 주면 모델이 이 작업 폴더의 보관 VM을 지울 수도 있고, 지운 디스크는 되돌릴 수 없다.
- **네트워크는 모델이 연다.** `vm_run`의 `network_allow`에 모델이 적은 호스트로 VM이 HTTPS를 열 수 있다.
- **`-AllowHostPath`로 준 폴더에는 모델이 쓸 수 있다.** 그 폴더를 VM에 쓰기 가능으로 붙일지도 모델이 정한다. VM에서 받은 파일에는 '웹에서 받은 파일' 표시(Mark of the Web)가 없다.
- **링크 검사는 한 시점에 한다.** 검사한 뒤에 생기거나 바뀐 링크는 보지 못한다.
- **도구 호출은 이 PC에 흔적을 남긴다.** 첫 `vm_run`은 컨테이너 레이어를 준비하고, 동의 기록을 쓴다.
- **메시지에 이 PC의 경로가 보일 수 있다.** 오류와 안내에 든 경로가 모델에 간다.

관리자 권한으로 돌리고 싶지 않은 AI 도구에는 이 서버를 등록하지 않는다.

## 문제가 생기면

- 모든 도구가 관리자 PowerShell 안내로만 답한다 → AI 도구를 관리자 터미널에서 다시 시작한다.
- 이 PC의 경로를 거부한다 → 등록할 때 `-AllowHostPath`에 그 폴더를 적었는지, 경로가 링크를 거치지 않는지 본다.
- 값을 거부하거나 시간 안에 끝나지 않는다 → [문제 해결](troubleshooting.md#mcp-도구가-값을-거부하거나-시간-안에-끝나지-않는다)의 표를 본다.

자세한 것은 [문제 해결](troubleshooting.md#mcp-도구가-관리자-powershell-안내로만-답한다)과 [보안 모델](security-model.md#mcp-서버)에 있다.
