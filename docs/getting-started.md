[English](en/getting-started.md) | 한국어

# 시작하기

이 문서는 빌드부터 첫 VM을 켜고 끄기까지를 다룬다. 모든 명령은 **관리자 권한 Windows PowerShell 5.1**에서 실행한다. 빌드하지 않고 릴리스 zip을 받았다면 [1. 준비](#1-준비)의 1번과 2번만 하고 [zip으로 받아 쓰기](#zip으로-받아-쓰기)로 간다.

## 1. 준비

1. Windows 11 x64 Pro 또는 Enterprise인지 확인한다(`winver`).
2. Windows Sandbox 기능을 켠다. 이미 켜져 있으면 건너뛴다.

   ```powershell
   Get-WindowsOptionalFeature -Online -FeatureName Containers-DisposableClientVM
   # State가 Disabled이면(재부팅 필요):
   Enable-WindowsOptionalFeature -Online -FeatureName Containers-DisposableClientVM -All
   ```

3. 빌드 도구: Visual Studio 2022 또는 Build Tools에서 "C++를 사용한 데스크톱 개발" 워크로드를 설치한다. CMake와 Ninja가 함께 설치된다.

> [!NOTE]
> 위 기능 켜기는 사용자가 직접 한다. Wintainer는 Windows 기능을 켜거나 끄지 않는다.

## 2. 빌드

```powershell
cd wintainer
.\scripts\build-dbi.ps1            # 구성 + 빌드 + 시험
.\scripts\build-dbi.ps1 -SkipTests # 시험 없이 빌드만
```

- 결과물은 `tmp\build\windows-x64-debug\`에 생긴다. CMake는 빌드 폴더가 저장소의 `tmp\` 밖이면 멈춘다.
- 일부 시험은 실제 broker와 named pipe를 쓴다. 다른 Wintainer VM이 켜져 있으면 `owned_workspace_and_real_ipc`가 실패할 수 있다. 그때는 VM을 끄고 다시 돌린다.

## 3. 배포 묶음 만들기

```powershell
.\scripts\package-wintainer.ps1                       # → tmp\dist\Wintainer-<시각>
.\scripts\package-wintainer.ps1 -Root D:\Wintainer\root # 작업 환경 위치(root)를 따로 정할 때
```

묶음에 들어가는 것:

| 파일 | 역할 |
|---|---|
| `wintainer.ps1`, `wintainer.cmd` | 도커식 명령줄(`.cmd`는 cmd.exe용) |
| `wintainer-core.ps1` | 실행기(`scripts\dbi-workspace.ps1`과 같은 내용) |
| `wintainer-mcp.ps1`, `wintainer-mcp.cmd` | AI 도구 연결용 MCP 서버. [AI 도구 연결](mcp.md) |
| `dbictl.exe` | broker와 저수준 명령 |
| `wintainer-gui.exe`, `DbiView.exe`, `GuestControl.exe` | 모아 보기, VM 창, AI 조작 |
| `WorkspaceAgent.exe`, `WorkspaceSession.exe`, `GuiProbe.exe` | VM을 켤 때 붙는 게스트 프로그램 |
| `DbiBoot.exe` | 레이어에 들어가는 부트스트랩 |
| `profiles\`, `contracts\` | 빌드 프로파일과 실행 계약 |
| `wintainer.json` | 작업 환경 위치(root) |
| `manifest.json` | 파일 해시, 레이어 지문, 빌드 정보 |

`DbiBoot.exe`가 `scripts\layer-inputs.json`의 고정값과 다르면 묶음을 만들지 않는다. 저장소 위치와는 상관없고, 대개 MSVC 버전이 다를 때다. 시험용이면 `-NewLayer`를 붙인다. 이유와 대처는 [개발 문서](development.md#레이어-입력-고정)에 있다.

```powershell
.\scripts\package-wintainer.ps1 -NewLayer   # 고정값과 다른 DbiBoot.exe로 시험용 묶음 만들기
```

### 남에게 줄 묶음(릴리스)

```powershell
.\scripts\build-dbi.ps1 -Configuration Release
.\scripts\package-wintainer.ps1 -Build "$PWD\tmp\build\windows-x64-release" -NewLayer -Zip -Root '%LOCALAPPDATA%\Wintainer\root'
```

- `-Configuration Release`는 최적화한 프로그램을 `tmp\build\windows-x64-release`에 빌드한다. `-Build`로 그 폴더를 준다.
- `-Root`는 묶음의 `wintainer.json`에 적히는 작업 폴더(root)다. 환경 변수를 넣을 수 있고, 그 변수는 묶음을 실행하는 PC에서 풀린다. 그래서 zip 하나를 어느 PC에서나 쓰고, 사용자마다 작업 폴더가 한 곳으로 정해진다. `-Root`를 빼면 빌드한 PC의 경로가 적힌다.
- `-NewLayer`가 필요한 이유: Release 빌드의 부트스트랩(`DbiBoot.exe`)은 고정해 둔 Debug 빌드의 것과 다르다. Wintainer를 쓴 적이 없는 PC는 어차피 레이어를 새로 준비한다.
- `-Zip`은 묶음 폴더와 함께 `<폴더>.zip`, `<폴더>.zip.sha256`을 만든다. `.zip.sha256`에는 zip의 SHA-256이 적혀 있어, 받은 쪽이 `Get-FileHash`로 견주어 볼 수 있다.

### zip으로 받아 쓰기

빌드하지 않고 릴리스 zip을 받아 쓰는 순서다. [1. 준비](#1-준비)의 1과 2는 그대로 필요하다. 빌드 도구는 필요 없다.

1. zip을 자기 폴더에 푼다. Program Files나 Windows 아래에는 풀지 않는다.
2. 그 폴더에서 관리자 PowerShell을 연다.
3. `.\wintainer run`을 실행한다. 그 뒤는 [4. 첫 실행](#4-첫-실행)과 같다.

> [!NOTE]
> 프로그램에는 코드 서명이 없다. 내려받은 zip에는 Windows SmartScreen이 경고할 수 있다. 풀기 전에 zip의 속성 창에서 '차단 해제'를 하거나, 소스에서 직접 빌드한다.

## 4. 첫 실행

```powershell
cd tmp\dist\Wintainer-<시각>
.\wintainer run --name 첫VM      # 시험 단계 빌드 동의는 설치로 켜져 있다(끄기: .\wintainer config trial off)
```

- 이 PC·빌드에서 처음이면 Wintainer가 먼저 이 PC를 검증한다(`qualify`). 그다음 이 빌드의 레이어를 만든다. 합쳐서 10분 넘게 걸릴 수 있다.
- 다음부터는 같은 레이어를 재사용하므로 수십 초에 켜진다.
- 진짜 바탕화면(작업 표시줄·시작 메뉴)은 `run` 뒤 약 1분에 뜬다.
- `-d`를 붙이면 창을 열지 않는다. AI 조작은 창과 상관없이 된다.

### 한 번 나오는 Windows 업데이트 질문

첫 `run`이 VM을 켜고 나면 Wintainer가 한 번 묻는다(사람이 콘솔에서 실행했을 때만).

- 무엇을 묻나: Windows 누적 업데이트는 이 PC에 컨테이너 레이어가 둘 이상이면 설치되지 않는다(오류 0x8000ffff). Wintainer 이미지가 그 둘째 레이어다. 업데이트가 그렇게 막혔고 켜진 VM이 없을 때, Wintainer가 자기 이미지를 스스로 지워 길을 내줘도 되는지 묻는다.
- '예': 그렇게 한다. 지운 이미지는 업데이트 뒤의 다음 `run`이 다시 준비한다(몇 분). '예'는 이 Windows 빌드와 앞으로의 Windows 빌드에 적용되고, 그 뒤로는 지울 때 다시 묻지 않는다.
- '아니오': 지우지 않는다. 업데이트가 막히면 알려 주기만 하고, 직접 `wintainer yield -Execute`로 치운다. '아니오', '아니요', 'no'가 모두 거절이다.
- 답은 질문에 적힌 Windows 빌드와 함께 기록된다. 답 없이 넘기면 정하지 않은 채로 두고 다음 `run` 때 다시 묻는다. 정하기 전에는 꺼져 있다.
- 나중에 바꾸려면 `.\wintainer config autoclean on` 또는 `off`.

## 5. 쓰기

```powershell
.\wintainer ps                                  # 켜진 VM
.\wintainer exec 첫VM cmd.exe /c dir C:\Users\Public                # 출력이 이 창에 나오고, 그 종료 코드로 끝난다
.\wintainer cp C:\자료\in.csv 첫VM:C:\Users\Public\in.csv           # 파일 넣기
.\wintainer exec 첫VM cmd.exe /c "type C:\Users\Public\in.csv"      # 넣은 파일을 VM 안에서 읽기
.\wintainer cp 첫VM:C:\Users\Public\in.csv C:\결과\out.csv          # 꺼내기(C:\결과 폴더는 있어야 한다)
.\wintainer screenshot 첫VM -o 화면.png
.\wintainer view 첫VM                           # 창 열기(닫아도 VM은 계속)
.\wintainer mount 첫VM C:\자료                  # 켜진 VM에 폴더 붙이기(VM 안 Y:, Z: …)
```

- `exec`는 콘솔 프로그램이 끝날 때까지 기다려 출력을 보여 준다. 창 프로그램은 시작만 한다. 기다리지 않고 VM 바탕화면에 띄우려면 `exec -d 첫VM cmd.exe`처럼 쓴다.
- `cp`는 켜진 VM에 파일·폴더를 한 번 복사해 넣거나 꺼낸다. 이 PC 쪽은 전체 경로로 적는다. 이미 있는 파일은 바꿔 쓴다. 링크(정션, 심볼릭 링크)는 복사하지 않는다.
- 다른 버전의 Wintainer로 켠 VM에서는 이 두 명령이 "이 VM은 다른 버전으로 켠 것이라 이 명령을 모릅니다. VM을 끄고 새로 켜세요."라고 하고 멈춘다. 그 VM을 끄고 새로 켠다.
- 자세한 옵션은 [명령](cli.md#exec)에, AI 도구에 연결하는 방법은 [AI 도구 연결](mcp.md)에 있다.

VM 이미지에는 메모장이 없다. 메모장이 필요하면 `--app notepad`로 켜거나, 켜진 VM에 `wintainer mount 첫VM --app notepad`로 붙인다. 이 PC의 메모장을 그때 복사하고, VM을 끄면 복사본도 지운다.

## 6. 끄기

```powershell
.\wintainer stop 첫VM
```

VM은 한 번 쓰고 버린다. `stop`하면 VM 안의 파일이 사라진다. 남길 결과는 `:rw`로 붙인 호스트 폴더에 저장하거나, 끄기 전에 `cp`로 꺼낸다.

## 7. 지우기(제거)

```powershell
.\wintainer images                              # Wintainer가 이 PC에 만든 레이어·폴더 보기(지우지 않음)
.\wintainer.ps1 cleanup -Execute                # 다른 Windows 빌드용 레이어만 지움('삭제' 입력으로 확인)
.\wintainer.ps1 cleanup -All -Execute           # 전부 지움. VM을 모두 끈 뒤에 한다
```

`cleanup`은 Wintainer가 만든 자원만 지운다. 사용자의 Windows Sandbox와 그 자원은 건드리지 않는다.

## 다음

- [명령 전체](cli.md)
- [AI 도구 연결(MCP)](mcp.md)
- [문제 해결](troubleshooting.md)
- [보안 모델](security-model.md)
