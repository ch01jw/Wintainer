# GuiProbe — 캡처·입력 확인용 게스트 앱

GuiProbe는 창이 없는 상태에서도 화면 캡처·클릭·키보드 자동화가 실제로 되는지 확인하는 작은 Win32 앱이다. 제품 기능이 아니라 **시험 대상**이다. 소스는 [src/guest/GuiProbe/main.cpp](../src/guest/GuiProbe/main.cpp)이고, user32·gdi32·shell32·ole32만 쓰며 정적 CRT로 빌드해 게스트에 아무것도 설치하지 않아도 돈다.

## 화면에 그리는 것

- **카운터**: `--hz`(기본 20) 주기로 증가하는 큰 숫자. 캡처한 두 프레임의 값이 다르면 화면이 살아 있다는 뜻이다.
- **움직이는 검은 사각형**: 카운터에 따라 위치가 바뀌어, 줄이거나 잘린 프레임에서도 변화가 보인다.
- **카운터 코드**(오른쪽 위): 카운터 하위 32비트와 그 검사값(murmur3 fmix32)을 셀 두 줄로 그린다. 어긋나거나 가려지거나 두 값이 섞인 그림은 검사값이 맞지 않아 거부된다. 배치 규칙은 [src/guest/common/counter_code.hpp](../src/guest/common/counter_code.hpp)에 있다.
- `instance`, `run`(실행마다 새 GUID), 경과 시간과 측정 주기, 마지막 클릭, 마지막 키, 저장 횟수, 입력 중인 텍스트, `focus`/`foreground` 상태.

## 파일(UTF-8, `--dir` 기본값은 실행 파일 폴더)

| 파일 | 내용 |
|---|---|
| `guiprobe-<instance>-<run>.json` | 시작 기록: pid, hwnd, hz, session, topmost, 로그·입력 파일 경로 |
| `guiprobe-<instance>-<run>.log` | 한 줄에 한 이벤트: `시각\|카운터\|이벤트\|상세`(start, activate, focus, click, char, keydown, save, close, auto_exit, stop) |
| `guiprobe-<instance>-<run>.input.txt` | Enter를 누를 때마다 `시각\|카운터\|입력한 텍스트` |

## 실행

```text
GuiProbe.exe [--instance ID] [--dir DIR] [--hz N] [--seconds N] [--size WxH] [--topmost]
```

- `--seconds N`: N초 뒤 스스로 끝난다(자동 시험용). 이 모드에서는 오류를 대화상자 대신 `guiprobe-error.txt`에 쓴다.
- `--topmost`: 창을 맨 위에 띄우되 활성화하지 않는다.
- 창 클래스는 `DbiGuiProbeWindow`, 제목은 `GuiProbe [<instance>]`이다.
- 문자는 버퍼에 쌓이고, Backspace로 지우고, Esc로 비우고, Enter로 저장한다.

## 호스트 검사

창에 메시지를 직접 보내(`PostMessage`) 로그·저장·주기를 확인한다. `SendInput`을 쓰지 않으므로 호스트 커서와 포커스를 건드리지 않는다.

```powershell
python -B tests\test_guiprobe.py --exe tmp\build\windows-x64-debug\GuiProbe.exe --run-dir tmp\<새 폴더>
```

`SetTimer` 해상도(15.6 ms) 때문에 `--hz 20`은 약 16 Hz로 돈다.
