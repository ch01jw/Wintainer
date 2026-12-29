<div align="center">

<img src="docs/images/logo.png" alt="Wintainer 로고" width="96">

# Wintainer

AI 에이전트용 일회용 Windows 11 VM. 이 PC에 이미 깔린 Windows로 부팅합니다.

[English](README.md) · **한국어**

<img src="docs/images/hero.png" alt="wintainer 명령을 친 터미널과 그 명령이 다루는 VM 화면: 시작 메뉴가 열린 Windows 11 바탕화면" width="920">

</div>

Wintainer는 명령 한 줄로 깨끗한 Windows 11 VM을 켭니다. Windows Sandbox와 같은 방식으로 이 PC에 이미 있는 Windows 파일로 부팅하기 때문에, ISO를 받거나 Windows를 설치할 필요가 없습니다. 켜진 VM은 AI 에이전트나 스크립트가 명령줄이나 MCP로 다룹니다. 스크린샷을 찍고, 클릭하고, 입력하고, 프로그램을 실행하고, 파일을 복사합니다. VM을 끄면 그 디스크는 지워집니다.

아직 실험 단계이고 PC 한 대에서만 시험했습니다. 쓰기 전에 [한계](#한계)를 읽어 보세요.

## 기능

- 이미 설치된 Windows로 부팅합니다. ISO도, 미리 만들어 둘 이미지도 없습니다.
- VM은 20~60초에 켜지고, 끄면 지워집니다.
- 창을 띄우지 않아도 스크린샷, 마우스, 키보드, 클립보드를 쓸 수 있습니다.
- `exec`는 stdout, stderr, 종료 코드를 돌려주고, `cp`는 파일을 넣고 꺼냅니다.
- 도구 17개짜리 MCP 서버가 있어서 Claude Code 같은 MCP 클라이언트에 붙일 수 있습니다.
- VM 여러 대를 동시에 켤 수 있고, 이름, 메모리, 화면 크기를 VM마다 따로 정합니다.
- 허용하기 전에는 VM에 네트워크가 없고 이 PC의 파일도 보이지 않습니다. 폴더는 기본으로 읽기 전용으로 붙습니다.
- 명령은 Docker와 비슷합니다(`run`, `ps`, `exec`, `cp`, `stop`, `logs`). `--json`을 붙이면 스크립트에서 쓰기 좋게 JSON으로 답합니다.

## 사용법

<p align="center"><img src="docs/images/demo-loop.gif" alt="VM 한 대에서 한 여덟 단계: 스크린샷, 프로그램 실행과 그 출력·종료 코드, 콘솔 띄우기, 창 목록, 클릭, 입력, 창 하나만 찍기, 결과 읽기" width="920"></p>

위 그림은 VM 한 대에서 실제로 나온 출력과 스크린샷입니다. 에이전트는 보통 스크린샷을 찍고, 판단하고, 클릭하거나 입력하고, 결과를 확인하는 일을 되풀이합니다. 그 한 단계가 명령 하나이고, `--json`을 붙이면 답이 JSON 한 줄로 나옵니다.

```powershell
wintainer run --name agent                 # VM을 켠다
wintainer exec agent cmd.exe /c ver        # 프로그램을 실행하고 출력을 받는다
wintainer screenshot agent -o screen.png
wintainer click agent 320 240
wintainer type agent hello
wintainer cp C:\work\in.csv agent:C:\Users\Public\in.csv
wintainer stop agent                       # VM과 그 디스크를 지운다
```

VM은 끄면 사라집니다. 설치해 둔 것을 남기려면 보관 VM으로 만듭니다.

```powershell
wintainer run --keep --name dev            # 꺼도 디스크가 남는 VM
wintainer stop dev                         # 끈다. 디스크는 남는다
wintainer start dev                        # 같은 VM을 다시 켠다. 설치해 둔 것이 그대로 있다
wintainer rm dev                           # 디스크까지 지운다
```

그 밖에 자주 쓰게 될 것들입니다.

```powershell
wintainer run --name work -v C:\data -v C:\results:rw          # 폴더 붙이기(:rw가 없으면 읽기 전용)
wintainer run --name big -m 8g --resolution 1920x1080          # 메모리와 화면 크기
wintainer run --name web --network proxy --allow github.com    # 적어 준 주소로만 HTTPS 허용(시험 기능)
wintainer view work                                            # VM 하나를 창으로 보기
wintainer gui                                                  # 모든 VM을 한 창에서 보기

# 이 PC의 프로그램 하나만 보여 주는 VM
wintainer run --name code --program "$env:LOCALAPPDATA\Programs\Microsoft VS Code\Code.exe"
```

<p align="center"><img src="docs/images/overview-three-vms.png" alt="모아 보기 창의 VM 세 칸: VS Code로 코딩, Edge로 위키백과, 바탕화면" width="920"></p>

<p align="center"><sub>모아 보기 창(<code>wintainer gui</code>)에 뜬 VM 세 대: VS Code, 허용한 사이트만 열리는 Edge, Windows 바탕화면.</sub></p>

창을 닫아도 VM과 그 안에서 에이전트가 하던 일은 멈추지 않습니다. 모든 명령은 [명령](docs/cli.md)에 있고, VS Code, 브라우저, VM 네 대를 쓰는 예는 [쓰는 법과 예](docs/recipes.md)에 있습니다.

## MCP

`wintainer-mcp.ps1`은 stdio MCP 서버입니다. 쓰는 AI 도구에 등록하면 됩니다. Claude Code라면 이렇게 합니다.

```powershell
claude mcp add wintainer '--' powershell.exe -NoProfile -ExecutionPolicy Bypass `
    -File C:\path\to\wintainer-mcp.ps1 -AllowHostPath C:\work
```

`--`의 따옴표는 그대로 두세요. `claude`가 스크립트일 때(npm으로 설치한 경우) PowerShell이 따옴표 없는 `--`를 지워서 `unknown option '-NoProfile'` 오류로 실패합니다.

<details>
<summary>다른 클라이언트용 JSON 설정</summary>

```json
{
  "mcpServers": {
    "wintainer": {
      "command": "powershell.exe",
      "args": ["-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "C:\\path\\to\\wintainer-mcp.ps1", "-AllowHostPath", "C:\\work"]
    }
  }
}
```

</details>

도구는 명령줄과 같은 일을 합니다. `vm_run`, `vm_start`, `vm_stop`, `vm_list`, `vm_exec`, `vm_screenshot`, `vm_windows`, `vm_click`, `vm_move`, `vm_scroll`, `vm_drag`, `vm_type`, `vm_key`, `vm_clipboard_get`, `vm_clipboard_set`, `vm_copy_to`, `vm_copy_from`, `vm_mount`가 있습니다. `vm_run`에 `keep: true`를 주면 보관 VM이 되고 `vm_start`가 그것을 다시 켭니다. 보관 VM을 지우는 도구(`vm_remove`)는 서버를 `-AllowKeptRemove`로 띄웠을 때만 나옵니다.

등록하기 전에 알아 둘 것:

- Wintainer에는 관리자 권한이 필요해서 AI 도구를 관리자 터미널에서 시작해야 합니다. 서버의 권한은 그것을 띄운 도구와 같습니다.
- 파일은 `-AllowHostPath`로 넘긴 폴더 안에서만 오갑니다.
- VM 수, VM당 메모리, 도구마다의 제한 시간은 서버 옵션으로 정합니다.
- VM에서 돌아오는 글(프로그램 출력, 창 제목, 화면)이 모델을 엉뚱한 쪽으로 이끌 수 있습니다. 이것을 포함해 남는 위험은 [AI 도구 연결](docs/mcp.md)에 적어 두었습니다.

## 동작 방식

Windows Sandbox는 Windows를 한 벌 더 들고 다니지 않습니다. 호스트의 시스템 파일을 가리키는 얇은 레이어(dynamic base image, 줄여서 DBI — Wintainer 스크립트 이름의 `build-dbi.ps1` 등이 이 뜻입니다)를 만들고 거기서 VM을 부팅합니다. Wintainer는 같은 Windows 구성요소를 써서 Windows 빌드마다 그런 레이어를 하나 만들고, 그 위에 VM을 필요한 만큼 켭니다. VM들은 레이어를 읽기 전용으로 같이 씁니다. 각자 쓴 내용은 자기 디스크에 쌓이고, `stop`하면 그 디스크를 지웁니다.

VM 안의 작은 에이전트가 Hyper-V socket으로 호스트와 통신합니다. 그래서 VM에 네트워크가 없어도 스크린샷, 입력, `exec`, `cp`가 됩니다. 호스트에서는 `wintainer`와 MCP 서버가 broker 프로세스를 거치고, broker가 Windows Sandbox 플랫폼과 VM 안의 에이전트를 상대합니다.

자세한 내용은 [구조](docs/architecture.md)에 있습니다.

## 보안

프로그램은 Hyper-V로 격리된 VM 안에서만 실행됩니다. 기본 상태의 VM은 네트워크가 없고 호스트의 파일을 전혀 보지 못하며, 붙여 준 폴더도 따로 지정하지 않으면 읽기 전용입니다. 호스트와 VM은 정해진 요청(캡처, 입력, 실행, 복사)만 주고받습니다. `cp`는 정션과 심볼릭 링크를 따라가지도 받지도 않습니다. VM 안의 프로그램은 SYSTEM으로 실행됩니다. 경계는 VM 자체이기 때문입니다.

외부 보안 감사는 받지 않았습니다. 경계와 호스트에 남는 것은 [보안 모델](docs/security-model.md)에 적었습니다. 취약점은 공개 이슈로 올리지 말고 [SECURITY.ko.md](SECURITY.ko.md)에 적힌 방법으로 알려 주세요.

## 소스에서 빌드하기

아직 받아 쓸 수 있는 릴리스가 없어서 직접 빌드해야 합니다. Visual Studio 2022 또는 Build Tools의 "C++를 사용한 데스크톱 개발" 워크로드가 필요합니다.

```powershell
git clone https://github.com/ch01jw/Wintainer.git
cd Wintainer
.\scripts\build-dbi.ps1                # 빌드하고 시험을 돌린다
.\scripts\package-wintainer.ps1        # 실행할 수 있는 묶음을 tmp\dist\Wintainer-<시각>에 만든다
```

그다음 묶음 폴더에서 관리자 PowerShell로 `.\wintainer`를 실행합니다. PC는 Windows 11 Pro 또는 Enterprise이고 Windows Sandbox 기능이 켜져 있어야 합니다. 처음 하는 `run`은 Wintainer가 기본 레이어를 준비하느라 10분 넘게 걸립니다. 단계별 설명은 [시작하기](docs/getting-started.md)에 있습니다.

`DbiBoot.exe`가 고정해 둔 해시와 다르면 묶음 스크립트가 멈추는데, 대개 MSVC 버전이 달라서 그렇습니다. Wintainer를 한 번도 실행한 적 없는 PC라면 `-NewLayer`를 붙여 계속하면 됩니다. 이유는 [개발](docs/development.md#레이어-입력-고정)에 있습니다.

## 한계

- Windows Sandbox 플랫폼의 비공개 인터페이스(CmService)를 쓰기 때문에 Windows 업데이트로 동작이 달라질 수 있습니다. 지금까지 PC 한 대와 그 PC 안의 중첩 VM에서 시험했고, Windows 11 빌드는 26200.9711과 26300.9974였습니다. Windows 빌드가 바뀌면 Wintainer는 PC를 다시 확인한 뒤에 VM을 켭니다.
- Wintainer 이미지가 있는 동안 Windows 누적 업데이트가 오류 0x8000ffff로 실패할 수 있습니다. PC에 컨테이너 레이어가 둘 이상이면 Windows가 설치를 포기하기 때문입니다. `wintainer yield -Execute`로 이미지를 지우면 업데이트가 설치되고, 다음 `run`이 이미지를 다시 준비합니다. 첫 `run` 뒤에 이 일을 알아서 해도 되는지 한 번 묻습니다. [누적 업데이트와 레이어](docs/platform-support.md#누적-업데이트와-레이어)를 보세요.
- 보관 VM은 그것을 만든 Wintainer 이미지에 묶여 있습니다. 보관 VM이 있는 동안에는 `yield`가 그 이미지를 지우지 못해서, 막힌 누적 업데이트는 `wintainer rm`으로 보관 VM을 지울 때까지 막혀 있습니다. Windows 업데이트로 빌드가 바뀌면 그 전에 만든 보관 VM은 켜지지 않습니다. 다시 설치할 수 없는 것은 보관 VM에만 두지 마세요.
- 시작 메뉴와 작업 표시줄이 있는 바탕화면은 한 번에 VM 하나만 가질 수 있습니다. 나머지 VM은 프로그램 창만 보여 줍니다.
- VM 안에는 앱이 없습니다. 메모장도 없습니다. 이 PC의 프로그램 폴더를 붙이거나 VM 안에서 설치해야 합니다.
- 그래픽 지원은 호스트와 게스트 드라이버에 따라 다릅니다. 시험한 PC에서는 읽기 전용으로 마운트한 UEFN에 로그인해 프로젝트를 만들고 스폰 패드 설정을 바꿨습니다. 저장 후 프로젝트를 닫았다 다시 열어 변경 사항이 유지되는 것을 확인했습니다. 온라인 플레이 테스트는 미검증입니다. [UEFN 실행 절차와 검증 범위](apps/uefn/README.md)를 참고하세요.
- VM의 Windows는 항상 호스트와 같은 버전입니다.
- 명령 하나에 1~5초가 걸려서 빠르게 이어지는 입력에는 맞지 않습니다.

## 문서

- [시작하기](docs/getting-started.md): 설치, 첫 실행, 끄기, 지우기
- [쓰는 법과 예](docs/recipes.md)
- [명령](docs/cli.md)
- [AI 도구 연결(MCP)](docs/mcp.md)
- [보안 모델](docs/security-model.md)
- [문제 해결](docs/troubleshooting.md)
- [플랫폼 지원](docs/platform-support.md), [구조](docs/architecture.md), [개발](docs/development.md), [변경 기록](CHANGELOG.md)

일부 문서는 영어판이 [docs/en](docs/en/)에 있습니다.

## 기여

이슈와 풀 리퀘스트를 환영합니다. 먼저 [CONTRIBUTING.ko.md](CONTRIBUTING.ko.md)를 읽어 주세요. VM을 실제로 켜는 코드를 실험할 때는 평소 쓰는 PC 말고 중첩 Hyper-V VM에서 하세요.

## 라이선스

[Apache License 2.0](LICENSE). Copyright 2026 The Wintainer Authors([NOTICE](NOTICE)).

가상 디스플레이 드라이버(`src/guest/WintainerDisplay/driver.cpp`)는 Microsoft 예제를 고친 것이라 [MS-PL](src/guest/WintainerDisplay/LICENSE-MSPL.txt)을 따릅니다. [nlohmann/json](https://github.com/nlohmann/json)(MIT)은 실행 파일에 컴파일되어 들어가고, 그 라이선스는 묶음마다 `THIRD-PARTY-NOTICES.txt`로 들어 있습니다. 자세한 것은 [NOTICE.md](NOTICE.md)에 있습니다.

Wintainer는 Microsoft, Docker, Inc.와 관계가 없고 두 회사의 보증을 받지 않았습니다. Windows, Windows Sandbox, Hyper-V는 Microsoft 그룹의 상표이고 Docker는 Docker, Inc.의 상표입니다. 이 저장소와 빌드 결과물에는 Windows 바이너리가 들어 있지 않습니다. Wintainer는 실행되는 PC에 이미 설치된 Windows를 씁니다.
