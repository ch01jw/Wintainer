# 커널 디버거(시험 기능)

VM 하나만 커널 디버그 모드로 켜고, 호스트의 `kd`를 그 VM의 직렬 포트 통로에 붙인다. 드라이버를 시험하다 난 게스트 크래시를 잡거나, 부팅 때부터 붙어 커널을 멈춰 보는 용도다.

**`kd`는 VM이 부팅하기 전에 붙어야 연결된다.** 부팅한 뒤에 붙인 `kd`나 닫았다가 다시 붙인 `kd`는 연결되지 않고(`Waiting to reconnect...`), VM이 크래시했을 때만 잡는다. 이미 켜져 도는 VM에 나중에 끼어드는 것(`kd -b`)은 지원 범위가 아니다.

## 쓰는 법

```powershell
wintainer run --kd --trial --name 디버그
```

실행기는 VM ID가 정해지면 곧바로, VM이 부팅하기 전에 디버거가 붙게 한다.

- **사람이 콘솔에서 실행했고 이 PC에 `kd.exe`가 있으면** 실행기가 `kd` 창을 대신 연다. 그 창을 닫지 말고 둔다. 끼어들기는 그 창에서 Ctrl+Break다. 실행기는 Windows SDK의 Debugging Tools for Windows와 WinDbg 앱에서 Microsoft가 서명한 `kd.exe`만 찾는다. 경로를 지정하는 옵션은 없다(실행기가 관리자 권한으로 돌기 때문에 두지 않았다).
- **그 밖의 경우**(`kd.exe`가 없음, `--no-kd-window`, 환경 변수 `WINTAINER_KD=off`, 스크립트나 모아 보기 창에서 켬)에는 명령만 보여 준다. 다른 관리자 창에서 그 명령을 바로 실행한다. `reconnect` 옵션이 있어 통로가 생기기 전에 실행해도 기다렸다가 붙는다.

```text
커널 디버거: 지금 바로 관리자 창에서 실행해 두세요 → kd -k com:pipe,port=\\.\pipe\dbi-kd-<VM ID>,resets=0,reconnect
```

VM을 켜지 못했거나 다시 시도하게 되면 실행기가 연 `kd` 창은 실행기가 닫는다.

같은 옵션:

| 명령줄 | 옵션 |
|---|---|
| `wintainer` | `run --kd`(또는 `--kernel-debug`). 창을 열지 않으려면 `--no-kd-window` |
| `wintainer.ps1` | `start -KernelDebug -Trial`. 창을 열지 않으려면 `-NoKdWindow` |
| `dbictl` | `workspace start --kernel-debug --confirm-kernel-debug` |

## 동작

1. broker가 VM 저장소를 만든 직후, VM을 만들기 전에 그 저장소에 직렬 디버그 설정을 건다(`CmsInternalSetDebugConfiguration`).
2. 플랫폼이 그 저장소에만 디버그용 BCD 사본(`DEBUG DEBUGPORT=COM1 BAUDRATE=115200`)을 만든다. 레이어의 BCD는 그대로라서 같은 레이어를 쓰는 다른 VM은 영향을 받지 않는다.
3. VM을 만들 때 플랫폼이 통로 `\\.\pipe\dbi-kd-<VM ID>`를 연다.
4. VM을 끌 때는 VM을 닫은 뒤, 저장소를 지우기 전에 디버그 설정을 끈다. 끄기가 실패하면 저장소를 지우지 않고 `NeedsReconcile`로 남긴다. 다음 정리(`reconcile`)가 다시 끈다.

## 확인한 것

| 항목 | 결과 |
|---|---|
| 그 VM만 디버그 부팅 | 개발 PC와 실험실에서 확인. 이웃 VM은 디버그가 아니었다 |
| 게스트 크래시 잡기 | 개발 PC에서 1.5 s, 실험실에서 6.7–7.2 s 만에 `Fatal System Error`와 `kd>` 프롬프트 |
| 부팅 전에 붙인 `kd` | 실험실에서 VM 시작 2 s 뒤 `Kernel Debugger connection established`. 그 세션에서는 Ctrl+C·Ctrl+Break로 끼어들 수 있었다 |
| 부팅 뒤에 붙이거나 다시 붙인 `kd` | 연결되지 않았다(`Waiting to reconnect...`). 개발 PC에서는 `Could not write to pipe, 1450`도 보였다 |
| PC가 다시 시작된 뒤의 정리 | 실험실 3회, 개발 PC 1회: `cleanup -Execute`가 디버그 설정을 끄고 디스크를 지웠고 두 호스트 값이 없어졌다 |
| 끈 뒤 원래대로 | 두 호스트 값, 저장소, 통로가 모두 없어졌다. 서비스는 다시 시작되지 않았다 |

## 아직 확인하지 않은 것

- **`!analyze` 끝까지**: 심볼을 받는 데 오래 걸려(실험실 10분 넘음) 끝까지 보지 못했다.
- **통로의 접근 목록(DACL)**: 아직 읽지 못했다.
- **스크립트로 여러 번 끼어들기**: `kd`의 `-c` 명령은 첫 정지에서만 돈다. 스크립트가 두 번째로 끼어들면 VM이 멈춘 채 남았다(실험실).

## 호스트 영향

> [!WARNING]
> 디버그 VM이 있는 동안 플랫폼이 **호스트 전체** 값 두 개를 `0xFFFFFFFF`(무한 대기)로 바꾼다.

| 값 | 위치 |
|---|---|
| `BridgeServerConnectTimeout` | `HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Virtualization\Containers\UtilityVm` |
| `GnsRpcCallTimeout` | `HKLM\SYSTEM\CurrentControlSet\Services\hns\State` |

- 이 값은 디버그 설정을 끌 때만 지워진다. 저장소를 지우는 것으로는 지워지지 않는다. 그래서 Wintainer는 끄기 순서를 지킨다.
- 이 값들이 원래 있던 PC라면, 디버그를 끌 때 플랫폼이 원래 값까지 지운다. 켜기 전에 두 값이 없는지 확인한다.
- 플랫폼이 `UtilityVm` 키를 새로 만들 수 있다. 값이 없는 빈 키로 남으며, 다음 디버그 실행 때 다시 쓰인다.
- 그 VM이 있는 동안 다른 HCS 사용(Windows Sandbox, WSL)에 어떤 영향이 있는지는 확인하지 않았다. 디버그 VM을 켠 동안에는 그것들을 쓰지 않기를 권한다.
- broker 하나당 디버그 VM은 하나만 켠다.

## 끄기

```powershell
wintainer stop 디버그
```

디버거에 멈춘 VM은 끄는 데 몇 분 걸릴 수 있다(개발 PC 약 6분, 실험실 4초–7분). `kd` 프롬프트에서 VM을 멈춘 채 두면 `exec`도 몇 분 뒤 실패한다. 끝내기 전에 `kd`에서 `g`로 VM을 이어 준다. 강제로 끄지 말고 기다린다. `kd`는 그 뒤에 끈다.

## PC가 다시 시작됐을 때

디버그 VM이 켜진 채 PC가 다시 시작되면 그 VM의 디스크와 위의 호스트 값 두 개(`0xFFFFFFFF`)가 남는다. VM은 이미 없어서 `stop`은 할 수 없다. 다음 `run`이 이를 알려 준다. 아래 명령이 디버그 설정을 끄고 디스크를 지우며, 두 값은 그때 없어진다. 서비스는 다시 시작되지 않는다.

```powershell
.\wintainer.ps1 cleanup            # 무엇이 남았는지 보기
.\wintainer.ps1 cleanup -Execute   # '삭제' 입력으로 정리
```

## 게스트를 일부러 크래시시키기

시험할 때는 Microsoft Sysinternals NotMyFault를 VM 안에서 실행했다. NotMyFault는 이 저장소와 배포 묶음에 들어 있지 않다. 반드시 VM 안에서만 실행한다. `taskkill /f /im wininit.exe`로는 크래시가 나지 않았다(보호 프로세스).
