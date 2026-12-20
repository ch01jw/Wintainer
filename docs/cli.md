[English](en/cli.md) | 한국어

# 명령

Wintainer에는 명령줄이 셋 있다.

| 명령줄 | 누구를 위한 것 | 위치 |
|---|---|---|
| `wintainer` | 사람과 AI. 도커처럼 쓴다 | 묶음의 `wintainer.ps1`(개발 트리 `scripts\wintainer.ps1`) |
| `wintainer.ps1 <명령> -옵션` | 예전 쓰는 법. 실행기 옵션을 직접 준다 | 묶음의 `wintainer-core.ps1`(`scripts\dbi-workspace.ps1`) |
| `dbictl` | 실행기와 자동화. JSON 입출력 | `dbictl.exe` |

모두 관리자 PowerShell에서 실행한다. cmd.exe에서는 묶음의 `wintainer.cmd`가 같은 일을 한다.

AI 도구는 MCP 서버(`wintainer-mcp.ps1`)로 같은 일을 한다. 이 서버는 `wintainer`를 `--json`으로 실행할 뿐이다. [AI 도구 연결(MCP)](mcp.md)

## wintainer

```text
wintainer run [--name 이름] [-v 경로[:ro|:rw]]... [--app notepad] [--network proxy --allow 이름,...]
            [-m 4g] [-d] [--no-desktop] [--wait-desktop] [--program 프로그램] [--resolution 1920x1080]
            [--kd [--no-kd-window]] [--allow-extra-image] [--trial]
wintainer run --keep --name 이름 [run 의 옵션]
wintainer start 이름 [--name 을 뺀 run 의 옵션]
wintainer rm 이름                 (보관 VM: 디스크까지 지운다)
wintainer ps [-a] [-q]
wintainer stop <VM>...            (보관 VM이 아닌 VM에는 rm 도 같다)
wintainer exec [-d] [--wait] [-w 폴더] [--timeout 초] [--encoding oem|utf8] [--cmdline] [--json]
            <VM> <프로그램> [인자...]
wintainer cp <이 PC의 경로> <VM>:<VM 안 경로>
wintainer cp <VM>:<VM 안 경로> <이 PC의 경로>
wintainer view <VM>               (attach, open 도 같다)
wintainer mount <VM> <경로>[:ro|:rw]... [--app notepad]
wintainer screenshot <VM> [-o 파일.png] [--window HWND]
wintainer windows [VM]
wintainer click [VM] <X> <Y> [--right] [--double] [--window HWND]
wintainer move [VM] <X> <Y>
wintainer scroll [VM] <X> <Y> <칸수> [--horizontal]
wintainer drag [VM] <X1> <Y1> <X2> <Y2>
wintainer type [--window HWND] <VM> <글...>
wintainer key [VM] <키>
wintainer clipboard [VM] get | set <글...>
wintainer resolution [VM] 1920x1080
wintainer logs <VM> [-n 50]
wintainer inspect <VM>
wintainer desktop <VM>
wintainer gui                     (hub 도 같다)
wintainer images
wintainer qualify
wintainer prepare
wintainer yield [-Execute]
wintainer config autoclean on|off
wintainer config trial on|off
wintainer config language ko|en|auto
wintainer help
```

`<VM>`은 이름 또는 ID 앞부분(3자 이상)이다. 빼면 마지막으로 켠 VM이다(`exec`·`type`·`cp` 제외).

`ps`, `exec`, `cp`, `screenshot`, `windows`, 화면 조작 명령, `run`, `start`, `stop`, `rm`은 `--json`을 받는다. [--json](#--json)

### run

새 VM을 만들고 켠다.

| 옵션 | 뜻 |
|---|---|
| `--name 이름` | VM 이름. 다른 명령에서 이 이름으로 부른다 |
| `-v 경로` | 이 PC의 폴더·파일을 VM 바탕화면에 붙인다. 기본은 읽기 전용(`:ro`), `:rw`는 VM에서 고칠 수 있다. 파일은 복사본을 붙인다. VM 안에서는 드라이브 문자(Z:부터)로도 보인다 |
| `--app notepad` | 이 PC의 메모장(한국어 리소스 포함)을 복사해 VM 바탕화면에 '메모장'으로 붙인다. VM을 끄면 복사본도 지운다 |
| `--network proxy --allow 이름,...` | 시험 기능. 허용한 이름으로만 HTTPS가 나간다. 연결 기록은 `root\workspaces\<id>\egress.jsonl` |
| `-m 4g` | 메모리(1g~128g, 기본 4g). 이 PC의 메모리보다 크면 VM을 만들기 전에 거절한다. 지금 남은 메모리보다 크면 알리고 켠다 |
| `-d` | 창을 열지 않는다 |
| `--no-desktop` | 진짜 바탕화면을 만들지 않는다(앱 창 보기만) |
| `--wait-desktop` | 진짜 바탕화면이 준비된 뒤에 끝난다. 빼면 `run`은 VM이 켜지고 바탕화면 로그온을 시작해 둔 채로 끝날 수 있다(로그온은 그 뒤 최대 1분쯤 이어진다). `--json` 답의 `desktop`이 어느 쪽인지 알려 준다 |
| `--resolution WxH` | VM 화면 크기(640x480~7680x4320, 가로는 짝수). 켠 뒤 VM 안 가상 모니터를 그 크기로 맞춘다. 빼면 640x480 그대로. [화면 크기](#화면-크기) |
| `--program 프로그램` | 바탕화면 대신 그 프로그램 창 하나를 띄운다(`--no-desktop`을 겸한다). 이 PC의 프로그램 경로면 그 폴더를 읽기 전용으로 붙여 VM 드라이브 문자로 실행한다. 이 PC의 메모장은 `--app notepad`로 붙여 띄운다. `cmd.exe`처럼 VM 안에 있는 Windows 프로그램이나 그 밖의 글은 VM에서 그대로 실행한다. Edge(`msedge.exe`)에는 필요한 스위치를 붙인다 |
| `--kd` | 시험 기능. 이 VM만 커널 디버거를 켠다. `kd`는 VM이 부팅하기 전에 붙어야 해서, 실행기가 `kd` 창을 대신 열거나 명령을 바로 보여 준다. `--no-kd-window`는 보여 주기만 한다. [커널 디버거](kernel-debugging.md) |
| `--allow-extra-image` | 이 빌드용으로 다른 작업 폴더가 만든 레이어가 이미 둘 이상이어도 이미지를 하나 더 준비한다. 레이어가 늘면 Windows 누적 업데이트가 막힌다 |
| `--trial` | 이 명령만 시험 단계 빌드 실행에 동의한다. 동의는 설치로 켜져 있어 보통 필요 없다(`config trial off` 뒤에 쓴다) |

예:

```powershell
wintainer run --name 보고서 -v C:\자료 -v C:\결과:rw --app notepad
wintainer run --name 웹 --network proxy --allow example.com,*.github.com -d
wintainer run --name 코드 --program "$env:LOCALAPPDATA\Programs\Microsoft VS Code\Code.exe"
wintainer run --name 셸 --program cmd.exe
```

### ps, stop, view, mount

```powershell
wintainer ps -a                         # 꺼진 VM까지
wintainer stop 보고서 웹                # 여러 개를 한 번에
wintainer view 보고서                   # 앱 창 보기. 닫아도 VM과 AI 작업은 계속된다
wintainer mount 보고서 C:\새자료:rw     # 켜진 VM에 더 붙인다(다음 드라이브 문자)
```

### 보관 VM

VM은 끄면 디스크까지 지워진다. 보관 VM은 디스크가 남아서, 안에 설치한 프로그램과 써 둔 파일이 다음에도 그대로 있다.

```powershell
wintainer run --keep --name dev -m 8g    # 새 보관 VM(run 의 다른 옵션은 그대로 쓴다)
wintainer stop dev                       # VM 안의 Windows를 종료한 뒤 VM을 끈다. 디스크는 남는다
wintainer ps -a                          # 보관 VM과 그 상태도 나온다
wintainer start dev -v C:\data           # 같은 디스크로 다시 켠다. 메모리·붙인 폴더·네트워크·창은 이번에 준 대로
wintainer rm dev                         # 보관 VM을 디스크까지 지운다(먼저 꺼야 한다)
```

- 이름은 `a-z`, `0-9`, `-`, `_`로 1~32자이고 글자나 숫자로 시작한다. 보관 VM이 켜져 있는 동안에는 다른 명령에서도 이 이름이 그 VM의 이름이다. 다른 VM은 이 이름을 쓸 수 없다.
- `stop`과 `kill`은 보관 VM의 디스크를 지우지 않는다. `rm <이름>`만 지우고, 그것도 보관 VM의 이름과 정확히 같은 낱말일 때만이다. 그 밖의 낱말에는 `rm`이 전처럼 VM을 끈다.
- VM 안에서 Windows를 종료하면(`shutdown /s`) Wintainer가 VM이 없어진 것을 알아채고 `stop`과 같게 마무리한다. 보관 VM은 디스크가 남고, 다른 VM은 지워진다. VM 안에서 재시작해도(`shutdown /r`) 똑같이 끝난다. 보관 VM은 `start`로 다시 켜면 이어지고, 다른 VM은 안의 것과 함께 사라진다.
- `ps -a`에 나오는 상태: `running`, `stopped`, 끊김(켜진 채 PC가 재시작했거나 broker가 끝난 경우. 디스크는 남아 있고 다음 `start`가 기록을 정리한다), `lost`(Windows에 디스크가 없다. `rm`이 기록을 지운다).
- `--json`을 붙이면 `ps`가 보관 VM을 `kept` 아래에 보여 주고(`name`, `state`, `created_at`, `last_stopped_at`, `starts`, `vm`), `run --keep`과 `start`의 답에 `kept`(이름)가 들어간다.
- 보관 VM은 그것을 만든 이미지에 묶여 있다. `cleanup`과 `yield`는 그 이미지를 "보관 중"으로 보여 주고 지우지 않는다. 그래서 그 이미지 때문에 막힌 Windows 누적 업데이트는 보관 VM을 지울 때까지 막혀 있다. Windows 업데이트로 빌드가 바뀌면 그 전에 만든 보관 VM은 켜지지 않는다(`rm`으로 지운다).
- 디스크 삭제를 아직 관측하지 못한 Windows 빌드에서는 `rm`이 `cleanup -Execute`처럼 시험 기능이다. 시험 동의(기본으로 켜져 있다)가 있거나 `--trial`을 붙이면 실행된다.
- `--kd`와 함께 쓸 수 없다. 작업 폴더 하나에 보관 VM은 64개까지다.

### exec

VM 안에서 프로그램을 실행한다. 2026-12-03부터 콘솔 프로그램의 출력과 종료 코드를 돌려준다(docker exec처럼).

```powershell
wintainer exec 보고서 cmd.exe /c dir C:\Users\Public            # 출력이 이 창에 나오고, 그 프로그램의 종료 코드로 끝난다
wintainer exec -w C:\Users\Public 보고서 cmd.exe /c dir         # 작업 폴더를 정해서
wintainer exec --timeout 60 보고서 cmd.exe /c "ping -n 100 127.0.0.1"   # 60초가 지나면 끝낸다(종료 코드 124)
wintainer exec --encoding utf8 보고서 Z:\app.exe --version      # UTF-8로 출력하는 프로그램(Z:는 붙인 폴더)
wintainer exec 보고서 Z:\Code.exe Y:\                           # 창 프로그램: 시작만 하고 pid를 알려 준다
wintainer exec -d 보고서 cmd.exe                                # VM 바탕화면에 보이는 cmd 창을 띄운다
```

옵션은 `<VM>` 앞에 쓴다. `<VM>` 뒤에 오는 것은 모두 프로그램과 그 인자다.

| 프로그램 | 하는 일 |
|---|---|
| 콘솔 프로그램 | 끝날 때까지 기다린다. 표준 출력은 줄이 나오는 대로 보여 주고, 표준 오류는 stderr로 보낸다. 명령은 그 프로그램의 종료 코드로 끝난다 |
| 창(GUI) 프로그램(브라우저 등) | 전처럼 시작만 하고 pid를 알려 준다. 시작만 한 프로그램은 놓아 주고, 그 출력은 Wintainer가 보관하지 않는다. `--wait`를 붙이면 이것도 끝날 때까지 기다린다 |

| 옵션 | 뜻 |
|---|---|
| `-d` | 기다리지 않는다. VM 바탕화면에 시작만 한다. 콘솔 프로그램은 자기 콘솔 창을 띄운다. 2026-12-03 전의 `exec`가 하던 일이다 |
| `--wait` | 창 프로그램도 끝날 때까지 기다린다 |
| `-w 폴더` | VM 안 작업 폴더 |
| `--timeout 초` | 그 시간이 지나면 프로그램과 그 프로그램이 시작한 것을 끝낸다. 명령은 종료 코드 124로 끝난다 |
| `--encoding oem\|utf8` | 출력 바이트를 읽는 방법. 기본 `oem`은 콘솔 코드 페이지다(`cmd.exe`가 쓰는 것). UTF-8로 쓰는 프로그램에는 `utf8` |
| `--cmdline` | `<VM>` 뒤의 한 단어를 명령줄 전체로 그대로 쓴다. 명령줄을 이미 한 문자열로 갖고 있는 호출자를 위한 것이다 |
| `--json` | 결과를 JSON 한 줄로. 출력 글은 손대지 않고 그대로 담는다 |

`exec` 자신이 내는 종료 코드:

| 종료 코드 | 뜻 |
|---|---|
| 124 | `--timeout`이 지나 프로그램을 끝냈다 |
| 125 | VM에 요청하지 못했다 |
| 127 | VM이 그 프로그램을 시작하지 못했다 |

그 밖의 값은 프로그램의 종료 코드다.

- 프로그램은 VM 안에서 SYSTEM 계정으로 돈다. 입력(stdin)은 비어 있어서, 입력을 기다리는 프로그램에 답을 줄 수 없다.
- 출력에 든 제어 문자와 이스케이프 시퀀스는 이 (관리자) 콘솔에 찍기 전에 지운다. `--json`일 때는 글을 그대로 돌려준다.
- 출력은 나눠서 읽어 온다. 프로그램이 읽어 가는 것보다 빨리 약 4 MB 넘게 쓰면, 아직 읽지 않은 것 가운데 가장 오래된 출력을 잃는다. 그때는 몇 바이트를 잃었는지 말해 준다.
- 시작 요청에 답이 오지 않으면 같은 요청을 다시 묻는다. 그래도 프로그램이 두 번 시작되지는 않는다.
- 실행할 명령줄을 담은 요청 파일은 호출이 끝나면 지운다. 호출이 밖에서 끊겨(창을 닫음, 시간 제한) 남은 파일은 다음에 명령을 실행할 때 지운다.
- 다른 버전의 Wintainer로 켠 VM(Wintainer를 바꾸기 전에 켠 VM)에서는 명령이 "이 VM은 다른 버전으로 켠 것이라 이 명령을 모릅니다. VM을 끄고 새로 켜세요."라고 하고 멈춘다. `cp`도 같다. 그 VM을 끄고(`wintainer stop <VM>`) 새로 켠다(`wintainer run ...`).

### cp

켜진 VM과 이 PC 사이에 파일이나 폴더를 복사한다(docker cp처럼). 한쪽은 `<VM>:<VM 안 경로>`, 다른 쪽은 이 PC의 경로다.

```powershell
wintainer cp C:\자료\in.csv 보고서:C:\Users\Public\in.csv     # 넣기
wintainer cp C:\자료 보고서:C:\Users\Public\                  # 폴더 넣기(C:\Users\Public\자료)
wintainer cp 보고서:C:\Users\Public\out.csv C:\결과           # 꺼내기(C:\결과가 폴더면 C:\결과\out.csv)
```

**받는 이름**

- 받는 쪽이 이미 있는 폴더면, 복사한 것이 그 안에 원래 이름으로 들어간다. VM 안 경로는 `\`로 끝나게 적어도 폴더로 본다. 그 밖에는 적은 경로가 새 이름이 된다.
- VM에서 꺼내 이미 있는 폴더에 받을 때는 VM 안 경로의 마지막 이름이 받는 이름이 된다. 그래서 그 경로는 진짜 파일·폴더 이름으로 끝나야 한다. VM 안 경로에 `.`이나 `..` 부분이 있으면 넣을 때든 꺼낼 때든 거부한다.
- VM에 넣을 때 그 위의 폴더가 VM에 없으면 만든다. 꺼낼 때 이 PC 쪽은 받을 폴더가 이미 있어야 한다.
- 이미 있는 파일은 바꿔 쓴다.
- 폴더를 자기 자신 안으로 복사하지는 않는다.

**이 PC 쪽 경로**

- 드라이브 루트 아래의 로컬 전체 경로여야 한다(예: `C:\자료\in.csv`). 드라이브 루트 자체(`C:\`)와 네트워크 경로는 쓰지 않는다. 네트워크 드라이브의 문자와 `subst`로 폴더에 붙인 드라이브 문자도 쓰지 않는다. 경로에 `*`나 `?`는 쓰지 않는다.
- Wintainer 자신의 작업 폴더(root)나 실행기 폴더(`<root>.launcher`)와 겹치는 경로는 거부한다. 그 폴더이거나, 그 폴더를 품고 있거나, 그 폴더 안에 있는 경로가 모두 해당된다.
- 받는 쪽(VM에서 꺼낼 때 이 PC의 경로)은 Windows 폴더, ProgramData, Wintainer를 실행하는 폴더(묶음 폴더)와 겹쳐도 같은 방식으로 거부한다.
- 규칙은 Windows가 실제로 쓰는 경로를 본다. 끝의 점과 공백은 떼고, 짧은(8.3) 이름은 긴 이름으로 바꾼 뒤에 검사한다(`C:\ProgramData.`는 `C:\ProgramData`로 본다). 보호하는 폴더와 적어 준 경로는 링크를 따라간 실제 위치로도 비교한다.
- 받는 쪽 경로가 정션이나 심볼릭 링크를 거치면 거부한다. 다른 곳의 다른 이름이기 때문이다. OneDrive가 관리하는 폴더처럼 그 자리가 곧 그 폴더인 곳은 받는다.
- 받을 폴더 안에 이미 있는 정션이나 심볼릭 링크도 거치지 않는다. 복사하다가 그런 것을 만나면 멈춘다.
- 경로의 한 부분이 있기는 한데 그 위 폴더의 목록을 읽을 수 없어 확인할 수 없으면 그 경로는 쓰지 않는다.

**링크**

- 링크(정션, 심볼릭 링크)는 복사하지도 따라가지도 않는다.
  - VM에 넣을 때: 이 PC 폴더 안의 링크는 빼고 복사한다.
  - VM에서 꺼낼 때: VM 안 폴더에 있던 링크는 건너뛰고, 몇 개였는지 알려 준다. VM 안 경로 자체가 링크면 복사하지 않는다.
- VM에서 나온 것은 먼저 VM과 공유하는 전송 폴더 밖으로 옮긴다. 옮긴 뒤에는 VM이 그 폴더에 닿을 수 없다(VM이 하드 링크로 둘째 이름을 만들어 둔 파일은 그 뒤에도 내용을 바꿀 수 있다. 달라지는 것은 받는 내용뿐이다). 그다음 받을 자리로 항목을 하나씩 복사한다. 어디에든 링크가 있으면 복사를 멈춘다.
- 받은 파일은 보통 파일이다. VM이 붙인 숨김·시스템 표시는 옮기지 않는다.

**전송 폴더**

- 복사는 실행기 폴더(`<root>.launcher`) 아래의 VM별 폴더 두 개를 거친다. 둘은 VM이 켜져 있는 동안 그 VM과 공유된다. 넣을 것을 두는 폴더는 읽기 전용으로, VM이 꺼낼 것을 두는 폴더는 쓰기 가능으로 공유한다.
- 꺼낼 것을 두는 폴더는 그 VM에서 한 번 꺼낸 뒤부터 VM이 꺼질 때까지 VM이 쓸 수 있는 곳으로 남는다. 크기 제한은 없다(`:rw`로 붙인 폴더와 같다).
- 한 VM에서 `cp`는 한 번에 하나만 한다.
- 다른 버전의 Wintainer로 켠 VM에서는 `cp`가 "이 VM은 다른 버전으로 켠 것이라 이 명령을 모릅니다. VM을 끄고 새로 켜세요."라고 하고 멈춘다.

### 화면 조작

AI 도구가 쓰는 것과 같은 동작이다. 좌표는 VM 화면의 픽셀이고, `screenshot`으로 찍은 그림의 좌표와 같다.

| 명령 | 하는 일 |
|---|---|
| `wintainer windows [VM]` | 창 목록: HWND, PID, 제목, 종류(class), 위치, 크기 |
| `wintainer click [VM] <X> <Y> [--right] [--double] [--window HWND]` | 클릭. `--right`는 오른쪽 버튼, `--double`은 두 번 |
| `wintainer move [VM] <X> <Y>` | 포인터를 옮긴다 |
| `wintainer scroll [VM] <X> <Y> <칸수> [--horizontal]` | 휠을 돌린다. 칸수는 -30~30이고 양수가 위쪽이다. `--horizontal`은 가로 휠 |
| `wintainer drag [VM] <X1> <Y1> <X2> <Y2>` | 첫 점에서 누르고 둘째 점에서 뗀다 |
| `wintainer type [--window HWND] <VM> <글...>` | 글을 입력한다. `<VM>` 뒤는 모두 입력할 글이다 |
| `wintainer key [VM] <키>` | 키 하나나 조합: `enter`, `esc`, `tab`, `ctrl+s`, `alt+f4`, `win+r`, `f5`, `up` … `win+l`은 거부한다 |
| `wintainer clipboard [VM] get` | VM 자신의 클립보드에 든 글을 읽는다 |
| `wintainer clipboard [VM] set <글...>` | VM 자신의 클립보드에 글을 넣는다 |

```powershell
wintainer windows 보고서
wintainer click 보고서 200 150
wintainer click 보고서 640 360 --right
wintainer scroll 보고서 400 300 -3
wintainer type 보고서 안녕하세요
wintainer key 보고서 ctrl+s
wintainer clipboard 보고서 get
```

- `--window HWND`(또는 `HWND:PID`)는 화면이 아니라 그 창 하나에 보낸다. 로그인된 바탕화면이 없는 VM에서도 된다. HWND와 PID는 `windows`가 보여 준다. `click`, `type`, `key`(키 하나만), `screenshot`이 받는다.
- 창에 보내는 클릭은 왼쪽 한 번이고, 좌표는 그 창만 찍은 그림(`screenshot --window`)의 픽셀이다.
- 오른쪽 버튼은 2026-12-03에 생겼다. 화면에 한 번 클릭하는 것만 된다(`--double`이나 `--window`와 함께 쓰지 않는다).
- 클립보드는 VM의 것이다. 이 PC의 클립보드는 읽지도 바꾸지도 않는다.
- VM에 입력한 글과 VM 클립보드에 넣은 글은 이 PC에 파일로 남지 않는다. 요청 파일은 호출이 끝날 때마다 지운다.

### --json

`ps`, `exec`, `cp`, `screenshot`, `windows`, 화면 조작 명령, `run`, `start`, `stop`, `rm`에 `--json`을 붙이면 결과를 JSON 한 줄로 찍는다. 이 명령을 부르는 프로그램을 위한 것이다.

```powershell
wintainer ps --json
wintainer exec --json 보고서 cmd.exe /c dir
wintainer screenshot 보고서 -o 화면.png --json
```

- JSON은 ASCII만 쓴다. 한글 같은 그 밖의 글자는 `\uXXXX`로 적는다.
- 진행 안내 줄은 stderr로 간다. stdout에는 결과 한 줄만 나온다.
- 오류는 `{"ok":false,"error":"..."}`이고 종료 코드는 1이다. `exec`는 위의 종료 코드(124·125·127)를 그대로 쓴다.
- `run`의 답은 `{"ok":true,"vm":"<ID>","name":"...","partial":false,"desktop":"preparing"}` 꼴이다. `desktop`은 진짜 바탕화면의 상태다: `ready`(준비됨), `preparing`(로그온 진행 중. `--wait-desktop`을 주면 끝날 때까지 기다린다), `skipped`(시도하지 않음. 이유는 `desktop_reason`), `unavailable`(이 빌드에서는 쓸 수 없음), `failed`, `none`(요청하지 않음).
- `run`이 바탕화면 로그온을 시작해 둔 채로 끝나도, 이 명령의 출력을 읽는 프로그램은 `run`이 끝나는 대로 출력의 끝을 본다(2026-12-08부터. 그전에는 로그온이 끝날 때까지 출력이 닫히지 않았다).

### screenshot, logs, inspect

```powershell
wintainer screenshot 보고서 -o 화면.png
wintainer screenshot 보고서 --window 131178 -o 창.png   # 창 하나만(HWND는 windows 가 보여 준다)
wintainer logs 보고서 -n 100            # VM 기록과(네트워크를 켠 VM이면) 연결 기록
wintainer inspect 보고서                # VM 기록 전체(JSON)
```

`screenshot`은 로그인된 바탕화면을 찍는다. 바탕화면이 없는 VM(`--no-desktop`, `--program`)에서는 떠 있는 창들을 한 장으로 그려 저장한다. 창 하나만 찍으려면 `--window HWND`(또는 `HWND:PID`)를 붙인다. 이것은 바탕화면이 없는 VM에서도 된다.

`inspect`의 `Running`은 VM의 실행 상태다. 현재 버전은 화면이 표시돼도 `automation_ready`를 `true`로 바꾸지 않는다. 이 값만으로 화면 준비 여부나 소요 시간을 판단할 수 없다.

### desktop

```powershell
wintainer desktop 보고서
```

그 VM을 로그인된 진짜 바탕화면으로 만든다. 바탕화면은 이 PC에 하나뿐이다. 다른 VM이 쓰고 있으면 그 VM을 먼저 끈다. 넘겨받기(`--take`)는 막아 두었다. 넘겨준 VM이 AI 세션을 잃기 때문이다.

바탕화면은 VM이 스스로 로그온해서 만든다(`dbictl workspace desktop-logon`).

1. 호스트가 이 PC의 바탕화면 자리를 먼저 잡는다.
2. VM 안의 에이전트가 콘솔 계정에 새 임의 비밀번호를 주고, 한 번만 쓰는 자동 로그온을 건다. 그다음 로그온 화면을 닫는다.
3. 로그온이 되면 에이전트는 바로 자동 로그온 설정을 원래대로 돌리고 비밀번호를 다시 바꾼다. 그리고 바탕화면이 입력을 받을 때까지 기다린 뒤 답한다.

비밀번호는 VM 밖으로 나가지 않는다. 실패했거나 결과가 확실하지 않으면 자리를 쥔 채로 끝내므로, 다른 VM이 로그온을 시도하지 않는다.

VM은 로그온 전에 바탕화면이 기대는 Windows 구성요소(`oobe\UserOOBE.dll`)가 Wintainer가 확인해 둔 것인지 본다. 아니면(Windows 업데이트로 바뀐 경우) 호스트가 동의할 때만 로그온한다. 실행기는 이 PC의 검증이 지금의 DLL로 바탕화면 유지까지 통과했을 때 동의를 준다. 그런 기록이 없으면 "VM을 끈 뒤 `wintainer qualify`를 한 번 하세요(약 15분)"라고 안내한다. 바탕화면을 원하는 `run`은 DLL이 바뀐 것을 보면 그 검증을 스스로 먼저 한다. 예전 방식(호스트의 `WindowsSandboxClient`로 숨김 로그온)은 실행기 옵션 `-DesktopVia viewer`로 남겨 두었다.

### gui, images, qualify, prepare, yield, config

| 명령 | 뜻 |
|---|---|
| `wintainer gui` | 모아 보기 창. 켜진 VM을 한 화면에 보고, 더블클릭으로 그 VM 창을 연다. 새 VM·끄기 버튼이 있다. 새 VM에서 '바탕화면' 또는 '프로그램 창'(고른 프로그램 하나, `run --program`과 같다)을 고른다. 동의를 껐으면 창의 새 VM은 `gui --trial`로 연 창에서만 된다 |
| `wintainer images` | Wintainer가 이 PC에 만든 레이어·폴더를 보여 준다(지우지 않음). 이 PC 전체의 컨테이너 레이어 수와 주인(Windows Sandbox 기본, 이 작업 폴더, 그 밖)도 보여 준다 |
| `wintainer qualify` | 이 PC와 Windows 빌드를 검증한다(수 분, Windows 업데이트가 바탕화면 구성요소를 바꾼 뒤에는 약 15분). `run`이 필요하면 먼저 자동으로 한다. 다만 바탕화면 검증이 실패로 기록된 뒤에는 `run`이 다시 시도하지 않으므로 직접 실행한다 |
| `wintainer prepare` | Windows 업데이트 뒤의 재검증을 미리 한다. 자동 정리가 켜져 있으면 옛 레이어도 지운다. 모아 보기 창이 열 때와 30분마다 스스로 한다 |
| `wintainer yield` | Windows 누적 업데이트가 Wintainer 이미지 때문에 설치되지 못할 때(오류 0x8000ffff) 이 작업 폴더의 이미지를 치운다. 그냥 실행하면 보기만 하고, `yield -Execute`가 확인을 받은 뒤 지운다. 업데이트·재부팅 뒤 다시 준비한다 |
| `wintainer config autoclean on\|off` | 옛 레이어 자동 정리. 켜면 켜진 VM이 없을 때 `prepare`와 마지막 VM의 `stop`이 업데이트가 남긴 옛 레이어를 지우고, 막힌 누적 업데이트에 스스로 비켜 준다. 사람이 정하기 전에는 꺼져 있고, 첫 `run` 뒤에 한 번 묻는다(아래) |
| `wintainer config trial on\|off` | 시험 단계 빌드 동의를 켜거나 끈다. 설치로 켜져 있다 |
| `wintainer config language ko\|en\|auto` | 명령줄과 창의 언어. `auto`(기본)는 Windows 표시 언어를 따른다(한국어면 한국어, 그 밖에는 English) |

자동 정리를 아직 아무도 정하지 않은 PC에서는, 사람이 콘솔에서 실행한 `run`이 VM을 켠 뒤 Wintainer가 한 번 묻는다. 막힌 Windows 누적 업데이트에 스스로 길을 내줘도 되는지다.

- '예': 업데이트가 막혔고 켜진 VM이 없을 때 Wintainer가 자기 이미지를 지운다. 다음 `run`이 이미지를 다시 준비한다. 이 Windows 빌드와 앞으로의 Windows 빌드에 적용되고, 그 뒤로는 지울 때 다시 묻지 않는다.
- '아니오': 지우지 않는다. 업데이트가 막히면 알려 주기만 한다. '아니오', '아니요', 'no'가 모두 거절이다.
- 답은 질문에 적힌 Windows 빌드와 함께 기록된다. 답이 없으면 정하지 않은 채로 두고 다음 `run` 때 다시 묻는다. 그때까지는 꺼져 있다.
- 나중에 바꾸려면 `wintainer config autoclean on|off`를 쓴다. `config autoclean on`만으로 켜면 Wintainer가 레이어 삭제를 이미 관측한 Windows 빌드에서만 지운다. 질문의 '예'처럼 시험 단계 빌드까지 넣으려면 `wintainer config autoclean on --trial`로 켠다.
- `--json`으로 부른 `run`과 모아 보기 창의 새 VM은 묻지 않는다.

이유와 조건은 [플랫폼 지원](platform-support.md#누적-업데이트와-레이어)에 있다.

모아 보기 창에서 새 VM을 요청하면 창 아래에 경과 시간이 표시된다. Windows 호환성 검증이 필요하면 먼저 검증용 VM이 나타났다가 자동으로 닫힌다. 명령줄의 바탕화면 검증 시간은 이 구간에만 해당한다.

모아 보기 창의 키:

| 키 | 하는 일 |
|---|---|
| 방향키, Home, End | VM 고르기 |
| Enter, 더블클릭 | 고른 VM의 창 열기 |
| Delete | 고른 VM 끄기(확인을 묻는다) |
| Ctrl+N | 새 VM |
| F5 | 목록 다시 읽기 |
| Esc | 고르기 해제 |
| 오른쪽 클릭, Shift+F10 | 창 열기·끄기·ID 복사 메뉴 |

### 화면 크기

```powershell
wintainer run --name 보고서 --resolution 1920x1080   # 켤 때
wintainer resolution 보고서 2560x1440                # 켜진 VM
```

- 모아 보기 창: 새 VM 대화상자의 **화면 크기**(기본 1920x1080, "바꾸지 않음"은 640x480), 켜진 VM은 카드 오른쪽 클릭 → **화면 크기**(1280x720·1600x900·1920x1080·2560x1440·3840x2160).
- 모아 보기 카드는 첫 화면을 받기 전까지 대기 상태를 표시한다. 화면이 도착하면 축소 전 원본의 픽셀 크기를 보여 준다. 연결이 끊기면 이전 화면과 크기를 지운다.
- 화면 크기 변경 결과를 기다리다 시간이 지나도 작업이 계속될 수 있다. 이때 창에는 결과를 확인하지 못했다고 표시한다.
- `wintainer screenshot`은 저장한 PNG의 픽셀 크기를 경로와 함께 표시한다. 창 하나를 캡처하면 그 창의 크기이고, 여러 창을 모아 그리면 합성 이미지의 크기다. 이 표시는 일반 텍스트 출력에만 적용된다.
- VM 안에 가상 모니터(Wintainer Display, IddCx 드라이버)를 붙여 그 크기로 맞춘다. VM마다 따로라서 여러 VM이 각자 다른 크기로 돌고, 바탕화면이 없는 VM(`--no-desktop`, 앱 창 보기)도 된다. 처음 한 번은 드라이버 설치를 포함해 10초 안팎, 그 뒤 바꾸기는 몇 초다.
- 드라이버는 VM 안에서만, 그 VM에서 만든 일회용 인증서로 서명해 설치한다(키는 서명 뒤 지우고, 인증서는 그 VM의 신뢰 목록에만 둔다). 이 PC에는 아무것도 설치하지 않는다.
- 목록에 없는 크기는 가상 모니터를 그 크기로 다시 붙인다. VM 안 기록: `C:\Windows\DBI\display\last-result.json`.
- 이 기능은 묶음에 `WintainerDisplay.exe`·`WintainerDisplay.dll`이 있어야 한다(빌드할 때 WDK NuGet 필요, `scripts/fetch-wdk.ps1`). 예전 방식(숨긴 RDP 연결로 바탕화면 VM 하나만)은 실행기 `-ResolutionVia rdp`로 남겼다.

### 언어와 테마

Wintainer는 한국어와 English로 말한다. 모아 보기 창의 설정(톱니바퀴) 메뉴에서 **언어**와 **테마**(자동·밝게·어둡게)를 고른다. 고른 값은 작업 폴더 옆의 `<root>.launcher\settings.json`에 남고, 명령줄(`wintainer config language`)도 같은 파일을 쓴다.

정하는 순서는 다음과 같다. 앞의 것이 이긴다.

1. 환경 변수 `WINTAINER_LANG`(`ko`·`en`), `WINTAINER_THEME`(`light`·`dark`). 그 셸에서만 적용된다.
2. `settings.json`의 `language`·`theme`.
3. Windows 설정. 언어는 표시 언어, 테마는 앱 모드(밝게·어둡게)를 따른다.

모아 보기 창에서 연 VM 창(DbiView)은 모아 보기 창과 같은 언어와 테마를 쓴다.

## wintainer.ps1(예전 쓰는 법)

```powershell
.\wintainer.ps1 start -Trial -Name 보고서 -Share "C:\자료|C:\자료\메모.txt" -ShareWritable "C:\결과"
.\wintainer.ps1 status
.\wintainer.ps1 demo                      # AI 조작 데모
.\wintainer.ps1 stop
.\wintainer.ps1 cleanup                   # 보기만
.\wintainer.ps1 cleanup -Execute          # 옛 레이어와 끝난 VM의 디스크 지우기('삭제' 입력)
.\wintainer.ps1 cleanup -All -Execute     # 전부 지우기(제거)
.\wintainer.ps1 start -Trial -AutoDelete on   # 재부팅으로 끝난 VM 디스크를 묻지 않고 지우는 정책
```

전체 옵션은 `Get-Help .\wintainer-core.ps1 -Detailed`로 본다.

## dbictl

`dbictl`은 실행기가 쓰는 저수준 명령이다. 결과는 JSON이고, 스키마는 [`schemas/`](../schemas)에 있다. 상태를 바꾸는 명령은 모두 `--confirm-*` 옵션을 요구한다.

**읽기 전용**

```text
dbictl inspect [--json] [--out NEW.json]                 호스트 조회
dbictl sandbox status [--out NEW.json]                   사용자 Windows Sandbox 실행 여부
dbictl profile generate | refresh                        이 PC의 관측 프로파일
dbictl image plan [--json] [--require-ready]             이미지 계획과 막는 이유(종료 코드 0/1/2/3)
dbictl image layers [--root DIR]                         이 PC 전체의 컨테이너 레이어와 주인
```

**작업 환경(broker)**

```text
dbictl workspace start --root DIR [--memory-mb 512..131072] [--viewer] [--trial-unverified-build]
                       [--kernel-debug --confirm-kernel-debug] --confirm-start
dbictl workspace list | status --id GUID | stop --id GUID --confirm-stop   --root DIR
dbictl workspace control --root DIR --id GUID --action ACTION.json
dbictl workspace share   --root DIR --id GUID --path DIR [--writable] --confirm-share
dbictl workspace shares  --root DIR --id GUID
dbictl workspace unshare --root DIR --id GUID --share-id GUID --confirm-unshare
dbictl workspace window  --root DIR --id GUID              DbiView 창
dbictl workspace view    --root DIR --id GUID [--port N]   로컬 브라우저 보기(loopback + 토큰)
dbictl workspace viewer  --root DIR --id GUID [--console ...]   WindowsSandboxClient 창
dbictl workspace desktop-logon --root DIR --id GUID [--report FILE] [--accept-unverified-part]   VM이 스스로 콘솔 로그온(진짜 바탕화면).
                                                          --accept-unverified-part: 확인해 두지 않은 UserOOBE.dll에서도 로그온(실행기가 검증 때와 검증을 통과한 PC에서만 붙인다)
dbictl workspace reconcile --root DIR --dry-run | --confirm-delete-storage --expect-storages GUID,...|none
dbictl workspace shutdown --root DIR --confirm-stop        쉬는 broker 끝내기
```

`--memory-mb`가 이 PC의 메모리(설치된 양과 Windows에 보이는 양 가운데 큰 쪽)보다 크면 `memory_exceeds_host`로 거절하고 broker를 시작하지 않는다.

`workspace control`의 요청 예:

```json
{"cmd":"windows"}
{"cmd":"capture"}
{"cmd":"capture","hwnd":262256,"pid":4000}
```

그 밖의 요청으로 `click`·`move`·`drag`·`scroll`(좌표), `type`(텍스트), `key`(가상 키), `run`(프로그램), `clipboard_get`·`clipboard_set`, `info`가 있다. 받는 필드는 `src/native/runtime/workspace.cpp`의 `validate_action`이 정한다. 창 지정 `capture`는 바탕화면이 없는 VM에서도 된다.

**개발·실험용**

`image build`, `instance *`, `storage create-cms`, `container create-cms`, `orchestrate`는 개발과 실험실 검증용이다. 제품 실행 경로는 `workspace`다. `dbictl --help`에 전체 목록이 있다.
