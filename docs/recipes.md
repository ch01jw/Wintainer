[English](en/recipes.md) | 한국어

# 쓰는 법과 예

처음부터 끝까지 따라 하는 사용법과, 자주 쓰는 구성의 예다. 명령과 옵션 전체는 [명령](cli.md)에, AI 도구에 붙이는 법은 [AI 도구 연결](mcp.md)에 있다.

모든 명령은 **관리자 PowerShell**에서 묶음 폴더(`tmp\dist\Wintainer-<시각>`, zip을 받았다면 그것을 푼 폴더)로 이동한 뒤 실행한다. cmd.exe에서는 같은 폴더의 `wintainer.cmd`로 `wintainer ps`처럼 쓴다. 옵션 전체는 [명령](cli.md)에 있다.

## 한눈에 보기

| 하고 싶은 일 | 명령 |
|---|---|
| VM 켜기 | `.\wintainer run --name 보고서` |
| 창 없이 켜기 | `.\wintainer run --name 보고서 -d` |
| 켜진 VM 보기 | `.\wintainer ps` (`-a` 꺼진 것까지) |
| 이 PC 폴더 넣기 | `.\wintainer run --name 보고서 -v C:\자료 -v C:\결과:rw` |
| 켜진 VM에 폴더 더 넣기 | `.\wintainer mount 보고서 C:\새자료` |
| VM 안에서 프로그램 실행(출력과 종료 코드를 받는다) | `.\wintainer exec 보고서 cmd.exe /c dir` |
| VM 바탕화면에 띄우기만 하기 | `.\wintainer exec -d 보고서 cmd.exe` |
| 켜진 VM에 파일·폴더 넣기 | `.\wintainer cp C:\자료\in.csv 보고서:C:\Users\Public\in.csv` |
| VM에서 파일·폴더 꺼내기 | `.\wintainer cp 보고서:C:\Users\Public\out.csv C:\결과` |
| 프로그램 하나만 띄운 VM | `.\wintainer run --name 코드 --program "C:\경로\앱.exe"` (모아 보기의 새 VM → '프로그램 창'도 같다) |
| 화면 저장 | `.\wintainer screenshot 보고서 -o 화면.png` |
| 창 목록, 클릭, 글 입력, 키 | `.\wintainer windows 보고서` / `click 보고서 200 150` / `type 보고서 안녕하세요` / `key 보고서 ctrl+s` |
| 결과를 JSON 한 줄로 | `.\wintainer ps --json` |
| AI 도구에 연결 | MCP 서버 `wintainer-mcp.ps1`. [AI 도구 연결](mcp.md) |
| 그 VM 창 열기 | `.\wintainer view 보고서` |
| 모든 VM 한 화면에 | `.\wintainer gui` |
| 진짜 바탕화면으로 | `.\wintainer desktop 보고서` |
| 기록 보기 | `.\wintainer logs 보고서` / `.\wintainer inspect 보고서` |
| 끄기 | `.\wintainer stop 보고서` |

`<VM>` 자리에는 이름이나 ID 앞부분(3자 이상)을 쓴다. 빼면 마지막으로 켠 VM이다(`exec`·`type`·`cp` 제외).

## 1. 처음 한 번

```powershell
.\wintainer run --name 첫VM     # 시험 단계 빌드 동의는 설치로 켜져 있다(끄기: config trial off). 처음이면 이 PC 검증 + 레이어 준비(10분 넘을 수 있음), 다음부터 수십 초
```

VM이 켜진 뒤 질문이 한 번 나온다. 막힌 Windows 누적 업데이트에 Wintainer가 스스로 길을 내줘도 되는지다. '예'나 '아니오'로 답한다(아래 8).

## 2. VM 켜고 끄기

```powershell
.\wintainer run --name 보고서 -m 4g      # 메모리 4 GB(기본). -d 는 창 없이
.\wintainer ps                           # 이름, ID, 상태, 메모리, 네트워크, 붙인 것
.\wintainer stop 보고서                  # 끄면 VM 안의 파일은 사라진다(레이어는 남아 재사용)
```

- VM은 한 번 쓰고 버린다. 남길 결과는 아래 `:rw` 폴더에 저장하거나, 끄기 전에 `cp`로 꺼낸다.
- 진짜 바탕화면(작업 표시줄·시작 메뉴)은 `run` 뒤 약 1분에 뜬다. VM이 스스로 로그온해서 만들고, 비밀번호는 VM 밖으로 나가지 않는다. 바탕화면은 이 PC에 하나라서 두 번째 VM부터는 앱 창 보기로 켜진다. 처음부터 바탕화면 없이 켜려면 `--no-desktop`. 바탕화면이 준비된 뒤에 `run`이 끝나게 하려면 `--wait-desktop`.

## 3. 파일 주고받기

```powershell
.\wintainer run --name 보고서 -v C:\자료 -v C:\결과:rw   # 자료는 읽기 전용, 결과는 VM이 쓸 수 있다
.\wintainer mount 보고서 C:\추가자료:rw                   # 켜진 VM에 더 붙이기
.\wintainer cp C:\자료\in.csv 보고서:C:\Users\Public\in.csv   # 붙이지 않고 한 번 복사해 넣기
.\wintainer cp 보고서:C:\Users\Public\out.csv C:\결과         # VM에서 꺼내기(C:\결과\out.csv)
```

- 붙인 폴더는 VM 바탕화면에 같은 이름으로 보이고, VM 안 드라이브 문자도 받는다(Z:, Y:, X: … 붙인 순서대로). `run`과 `mount`가 문자를 알려 준다.
- 기본은 읽기 전용이다. `:rw`를 붙인 폴더에 VM이 쓴 파일은 이 PC에 바로 생긴다.
- 파일 하나를 붙이면 원본이 아니라 복사본이 들어간다.
- `cp`는 파일이나 폴더를 통째로 복사한다. 받는 쪽이 이미 있는 폴더면 그 안에 원래 이름으로 들어가고, 아니면 적은 이름이 새 이름이 된다. 이미 있는 파일은 바꿔 쓴다.
  - 이 PC 쪽은 드라이브 루트 아래의 전체 경로로 적는다. Wintainer 자신의 작업 폴더·실행기 폴더와 겹치는 경로는 거부한다. 받는 쪽은 Windows, ProgramData, Wintainer를 실행하는 폴더와 겹쳐도 거부한다.
  - 링크(정션, 심볼릭 링크)는 복사하지도 따라가지도 않는다. VM에서 나온 것에 링크가 있으면 받지 않는다.
  - 전체 규칙: [cp](cli.md#cp)

## 4. VM 안에서 프로그램 쓰기

```powershell
.\wintainer exec 보고서 cmd.exe /c dir C:\Users\Public       # 콘솔 프로그램: 출력이 이 창에 나오고, 그 프로그램의 종료 코드로 끝난다
.\wintainer exec 보고서 cmd.exe /c "dir Z:\ > Y:\목록.txt"   # 3의 예라면 Z: 자료, Y: 결과(:rw)
.\wintainer exec 보고서 "C:\Program Files\앱\app.exe"        # 창 프로그램: 시작만 하고 pid를 알려 준다(--wait 는 끝날 때까지 기다린다)
.\wintainer exec -d 보고서 cmd.exe                           # 기다리지 않고 VM 바탕화면에 cmd 창을 띄운다
```

- 콘솔 프로그램은 끝날 때까지 기다린다(docker exec처럼). 표준 출력은 줄이 나오는 대로 보이고, 표준 오류는 stderr로 간다.
- 창(GUI) 프로그램은 전처럼 시작만 한다. 시작만 한 프로그램의 출력은 Wintainer가 보관하지 않는다. `-d`는 콘솔 프로그램도 기다리지 않고 VM 바탕화면에 띄운다. 2026-12-03 전의 `exec`가 하던 일이다.
- `-w 폴더`(작업 폴더), `--timeout 초`(넘으면 프로그램과 그 프로그램이 시작한 것을 끝내고 종료 코드 124), `--encoding utf8`(UTF-8로 쓰는 프로그램)이 있다. [exec](cli.md#exec)
- 프로그램은 VM 안에서 SYSTEM 계정으로 돌고, 입력(stdin)은 비어 있다. 입력을 기다리는 프로그램에 답을 줄 수 없다.
- 시작 요청에 답이 오지 않으면 Wintainer가 다시 묻는다. 그래도 프로그램이 두 번 시작되지는 않는다.
- 다른 버전의 Wintainer로 켠 VM(Wintainer를 바꾸기 전에 켠 VM)에서는 출력을 돌려주는 `exec`와 `cp`가 "이 VM은 다른 버전으로 켠 것이라 이 명령을 모릅니다. VM을 끄고 새로 켜세요."라고 하고 멈춘다. 그 VM을 끄고 새로 켠다.

VM 이미지에는 메모장·브라우저 같은 앱이 없다. 이 PC에 설치된 것을 붙여 쓴다.

**프로그램 하나만 띄우기**: VM을 켤 때 띄울 프로그램을 정하면, 바탕화면 대신 그 프로그램 창이 뜬다. 이 PC의 프로그램이면 그 폴더를 읽기 전용으로 붙여 실행한다. 모아 보기(`gui`)의 새 VM에서 '프로그램 창'을 고르고 '찾아보기'로 골라도 같다.

```powershell
.\wintainer run --name 코드 --program "$env:LOCALAPPDATA\Programs\Microsoft VS Code\Code.exe"   # 폴더가 Z:로 붙고 Z:\Code.exe 실행
.\wintainer run --name 셸 --program cmd.exe                                                     # VM 안 프로그램은 그대로(명령 프롬프트 창이 뜬다)
```

**메모장**

```powershell
.\wintainer run --name 메모 --app notepad -d        # 이 PC의 메모장을 복사해 VM 바탕화면에 '메모장'으로
.\wintainer exec 메모 "C:\Users\Public\Desktop\메모장.exe"
```

**VS Code로 코딩**

```powershell
.\wintainer run --name 코드 --no-desktop -v "$env:LOCALAPPDATA\Programs\Microsoft VS Code" -v C:\내프로젝트 -d
.\wintainer exec 코드 Z:\Code.exe Y:\                  # VS Code(Z:)로 프로젝트 폴더(Y:)를 연다
```

**브라우저(Edge)**: 이 PC의 Edge 폴더를 읽기 전용으로 붙이고, 허용한 사이트로만 HTTPS를 낸다.

```powershell
.\wintainer run --name 웹 --no-desktop -v "C:\Program Files (x86)\Microsoft\Edge\Application" --network proxy --allow ko.wikipedia.org,upload.wikimedia.org -d
.\wintainer exec 웹 Z:\msedge.exe --allow-run-as-system --do-not-de-elevate --no-first-run --user-data-dir=C:\edge-profile https://ko.wikipedia.org
```

- `--allow-run-as-system`과 `--do-not-de-elevate`는 꼭 필요하다. VM 안 프로그램은 SYSTEM 계정으로 실행되는데, 이 둘이 없으면 Edge가 창 없이 바로 끝난다.
- 브라우저 VM이 켜져 있는 동안에는 이 PC의 Edge 자동 업데이트가 미뤄질 수 있다. 끄면 풀린다.

## 5. 화면 보기

```powershell
.\wintainer screenshot 보고서 -o 화면.png   # 진짜 바탕화면 VM의 화면을 PNG로
.\wintainer view 보고서                     # 그 VM 창. 닫아도 VM과 AI 작업은 계속된다
.\wintainer gui                             # 모아 보기: 켜진 VM 전부, 더블클릭으로 그 VM 창
.\wintainer desktop 보고서                  # 이 VM을 진짜 바탕화면으로(다른 VM이 쓰고 있으면 그 VM을 먼저 끈다)
```

`--no-desktop` VM에는 바탕화면이 없어 `screenshot`이 떠 있는 창들을 한 장으로 그려 저장한다. 창 하나만 찍으려면 `screenshot --window HWND`를 쓴다(아래 6).

## 6. AI가 조작하기(창 목록·캡처·클릭·입력)

AI 도구가 쓰는 것과 같은 동작을 명령으로 할 수 있다. 좌표는 `screenshot`으로 찍은 그림의 픽셀(VM 화면 기준)이다.

```powershell
.\wintainer windows 보고서                            # 창 목록: HWND, PID, 제목, 종류, 위치, 크기
.\wintainer click 보고서 200 150                      # 클릭. --right 오른쪽 버튼, --double 두 번
.\wintainer move 보고서 200 150                       # 포인터만 옮기기
.\wintainer scroll 보고서 400 300 -3                  # 휠 3칸 아래로(양수는 위로)
.\wintainer drag 보고서 100 100 300 200               # 끌기
.\wintainer type 보고서 안녕하세요                    # 글 입력
.\wintainer key 보고서 ctrl+s                         # 키: enter, esc, tab, alt+f4, win+r, f5, up …
.\wintainer clipboard 보고서 set 붙여 넣을 글         # VM 자신의 클립보드(읽기는 get)
.\wintainer screenshot 보고서 --window 131178 -o 창.png   # 창 하나만 찍기
```

- `--window HWND`(또는 `HWND:PID`, `windows`가 보여 준다)를 주면 화면이 아니라 그 창 하나에 보낸다. 로그인된 바탕화면이 없는 VM에서도 된다.
- `--json`을 붙이면 결과가 JSON 한 줄로 나온다. 스크립트가 읽기 좋다. [--json](cli.md#--json)
- VM에 입력한 글과 VM 클립보드에 넣은 글은 이 PC에 파일로 남지 않는다. 요청 파일은 호출이 끝날 때마다 지운다.
- AI 도구에는 이 명령들을 MCP 도구로 내주는 서버가 있다. [AI 도구 연결](mcp.md)

더 낮은 단계로는 `dbictl workspace control`에 JSON 한 줄을 넘긴다. `<root>`는 묶음의 `wintainer.json`에 있고, `<ID>`는 `.\wintainer inspect 보고서`의 `id`(전체 ID)다.

```powershell
.\dbictl.exe workspace control --root <root> --id <ID> --action 요청.json
```

| 요청(JSON) | 하는 일 |
|---|---|
| `{"cmd":"windows"}` | 창 목록(hwnd, pid, 제목) |
| `{"cmd":"capture"}` | 화면 전체 PNG(진짜 바탕화면 VM) |
| `{"cmd":"capture","hwnd":131178,"pid":712}` | 그 창만 PNG(바탕화면 없는 VM도 됨) |
| `{"cmd":"click","x":200,"y":150}` | 화면 좌표 클릭 |
| `{"cmd":"click","x":497,"y":409,"frame_width":656,"frame_height":488,"hwnd":262256,"pid":3580}` | 창 캡처 기준 좌표로 그 창 클릭 |
| `{"cmd":"type","text":"안녕하세요\n두 번째 줄","hwnd":131178,"pid":712}` | 그 창에 글자 입력(한글·줄바꿈 가능) |
| `{"cmd":"key","vk":13,"down":true}` | 키 누르기(`down:false`로 떼기) |
| `{"cmd":"run","exe":"C:\\Windows\\System32\\cmd.exe /c dir"}` | 프로그램 실행 |

결과도 JSON이다. 캡처는 `result.reply.saved`에 PNG 경로가 온다.

## 7. 네트워크

```powershell
.\wintainer run --name 웹 --network proxy --allow example.com,*.github.com -d
.\wintainer logs 웹 -n 50            # 허용·거부된 연결 기록(root\workspaces\<id>\egress.jsonl)
```

- 기본은 네트워크가 없다. 프록시 모드는 허용한 이름으로만 HTTPS(443)를 낸다. 그 밖의 연결은 거부하고 기록한다.
- 시험 기능이다.

## 8. Windows 업데이트 뒤와 정리

```powershell
.\wintainer qualify --trial                     # 업데이트 뒤 한 번(run --trial 도 필요하면 자동으로 한다)
.\wintainer images                              # Wintainer가 이 PC에 만든 레이어·폴더 보기(지우지 않음)
.\wintainer.ps1 cleanup -Execute -Trial         # 다른 빌드용·옛 레이어 지우기('삭제' 입력 확인)
.\wintainer.ps1 cleanup -All -Execute -Trial    # 전부 지우기(제거)
```

- 지우기는 켜진 VM이 하나라도 있으면 거부한다. 모두 끈 뒤에 한다.
- Windows Sandbox가 켜져 있거나, PC를 막 켜서 플랫폼이 템플릿을 준비하는 중이어도 거부한다. 몇 분 뒤 다시 한다.
- 사용자의 Windows Sandbox와 그 자원은 지우지 않는다.
- Windows 누적 업데이트는 Wintainer 이미지가 있으면 막힐 수 있다. 사람이 콘솔에서 실행한 첫 `run`이 끝나면 Wintainer가 한 번 묻는다: 업데이트가 막혔고 켜진 VM이 없을 때 자기 이미지를 스스로 지워 길을 내줘도 되는지(다음 `run`이 다시 준비한다).
  - '예'는 이 Windows 빌드와 앞으로의 Windows 빌드에서 그렇게 한다는 뜻이다. 그 뒤로는 지울 때 다시 묻지 않는다.
  - '아니오', '아니요', 'no'는 모두 거절이다.
  - 답은 질문에 적힌 Windows 빌드와 함께 기록된다. 답이 없으면 다음 `run` 때 다시 묻는다. 정하기 전에는 꺼져 있어 알려 주기만 한다.
  - 나중에 바꾸기: `wintainer config autoclean on|off`. [플랫폼 지원](platform-support.md#누적-업데이트와-레이어)

## 예: VM 4대로 각자 다른 일

위 그림을 만든 명령이다(이름은 바꿔도 된다).

```powershell
.\wintainer run --name work --no-desktop -v "$env:LOCALAPPDATA\Programs\Microsoft VS Code" -v C:\내프로젝트 -d
.\wintainer run --name memo --no-desktop --app notepad -d -m 2g
.\wintainer run --name web --no-desktop -v "C:\Program Files (x86)\Microsoft\Edge\Application" --network proxy --allow ko.wikipedia.org,upload.wikimedia.org -d
.\wintainer run --name desktop -d                    # 진짜 바탕화면은 이 VM 하나
.\wintainer exec work Z:\Code.exe Y:\
.\wintainer exec memo "C:\Users\Public\Desktop\메모장.exe"
.\wintainer exec web Z:\msedge.exe --allow-run-as-system --do-not-de-elevate --no-first-run --user-data-dir=C:\edge-profile https://ko.wikipedia.org
.\wintainer gui
```
