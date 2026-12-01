# 🧠 Crow Memory — 프로젝트 컨텍스트 문서

> **버전:** v1.5.0 | **라이선스:** MIT | **저장소:** [myk1yt/crowmemory](https://github.com/myk1yt/crowmemory)
> **최종 갱신:** 2026-11-28 | **문서 목적:** 인간 및 AI를 위한 온보딩 가이드
> **실행 형태:** 네이티브 C++20 바이너리 `crow` (`crow.exe`). Python 런타임·빌드·테스트·설치 의존성 없음.

---

## 0. 지금 배포되는 것 (네이티브 v1.5.0)

Crow Memory는 **하나의 C++20 실행 파일**입니다. 데몬도, 포트도, 스케줄러도, 파이썬 가상환경도 없습니다. 에디터의 라이프사이클 훅이 짧은 `crow` 프로세스를 불러, 로컬 SQLite 파일(`~/.crow-memory/crow.db`)을 읽고 씁니다. 메모리는 모델이 생각하기 전에 도착하고, 빌드 결과는 셸이 끝난 뒤 기록됩니다.

| 항목 | v1.5.0 네이티브 (현재) | v1.5.0 서버리스 (Python, 레거시) | v1.5 MCP 서버 (역사) |
|------|----------------------|-------------------------------|---------------------|
| 실행 구조 | 훅 → `crow.exe` → SQLite | 훅 → `core/crow_cli.py` → SQLite | 상주 MCP 서버 (SSE + Streamable HTTP) |
| 상주 프로세스 / 포트 | 없음 (0개 상주, 포트 없음) | 없음 | `9020` / `9021`, Task Scheduler |
| 의존성 | 없음 (정적 링크에 가까운 단일 바이너리) | Python 3.11+ 표준 라이브러리 | torch, faiss, sentence-transformers, uvicorn, mcp |
| 데이터 | `~/.crow-memory/crow.db` (신경 상태 포함) | `~/.crow-memory/crow.db` | `memory/crow.bin` + `value_bank.json` |
| 설치 | `crow install --tools kimi-code` | `python scripts/install_plugin.py` | `install.py` / `install.ps1` |
| 회상 점수 | `0.5 × 토큰 코사인 + 0.5 × BM25` × 반감기 감쇠 × 중요도, + 신경 활성화 가산 | 동일 (신경 없음) | 행렬 투영 + FAISS 최근접 |
| 빌드 / 테스트 | CMake + CTest | unittest | unittest |

### 0.1 왜 "뇌 메모리"이지 "메모장"이 아닌가

메모장은 있는 글자를 그대로 돌려줍니다. Crow Memory는 **어떻게 코드를 쓰는지**를 기억합니다. 변수명 습관, 조기 반환 본능, 윈도우 인코딩 공포증 같은 것들이요. 그래서 "PDF 워커 메모리 누수 고쳐줘"라고 하면, Stack Overflow 평균 대신 **당신의 손버릇**으로 코드가 나옵니다.

다섯 가지 비유:

1. **해마 vs 대피질**: 해마(마크다운·RAG·명세)는 잃지 않는 정확한 사실을 맡고, Crow는 대피질의 편향(스타일·본능·아키텍처 중력)을 맡습니다. Crow는 지식 저장소가 아닙니다.
2. **모래언덕 vs 불도저**: 새 기억은 옛 기억을 밀어버리지 않고 모래언덕 모양을 다시 만듭니다. 각 레지스터가 자기 반감기(7~180일)대로 잊습니다.
3. **관찰자 효과**: Crow는 모델이 쓴 코드가 아니라 **사용자가 받아들인 코드**에서 배웁니다. 빌드 통과 후 사람이 손대지 않으면 +1.5, 바로 고쳐쓰면 -0.8입니다. 선생은 모델이 아니라 사용자입니다.
4. **까마귀**: 까마귀는 못을 기억하지 않고 휘두른 swing을 기억합니다. Crow도 코드가 아니라 코드를 쓸 때의 손을 기억합니다.
5. **표현형 진화**: 기본 가중치(유전자)는 못 고치지만, 시스템 프롬프트(표현형)는 고칠 수 있습니다. Crow가 룰을 제안하면, 사람이 승인할 때까지는 `[Unreviewed Model Suggestions]` 구역에만 머뭅니다.

### 0.2 설치 (5분 이내)

```bash
git clone https://github.com/myk1yt/crowmemory.git
cd crowmemory
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
./build/crow install --tools kimi-code     # Windows: build\crow.exe install --tools kimi-code
```

그 다음 **Kimi Code를 재시작**하세요. 설치기가 한 일:

- `~/.kimi-code/config.toml` — `[[hooks]]` 세 블록 (SessionStart, UserPromptSubmit, PostToolUse + matcher `Shell`)
- `~/.kimi-code/mcp.json` — stdio `crow-memory` 항목 (URL·포트 없음)
- `~/.kimi-code/skills/crow-memory/SKILL.md` — 스킬 설명

- 바이너리를 `<CROW_HOME>/bin/crow.exe`(또는 `crow`)로 원자적으로 복사합니다. 템플릿의 `<CROW_BIN>` 토큰은 그 절대 경로로 바뀝니다(JSON·TOML·.cmd 안에서는 백슬래시를 두 배로 이스케이프).
- 인코더 모델 두 벌을 `<CROW_HOME>/models/`로 복사하고 SHA-256을 검증한 뒤 `models/manifest.json`에 기록합니다: 주 인코더 `models/blink-multilingual-64M/`(다국어, 해시 핀은 `blink_manifest.json`)와 보조 `models/potion-base-8M/`(영어). 핀이 어긋난 파일은 덮어쓰지 않고 설치를 실패 처리하지도 않습니다(해시 인코더로 조용히 폴백). 런타임은 `tokenizer.json`을 파싱하거나 네트워크에 접속하지 않습니다.
- 선택한 도구의 어댑터를 배포합니다: Antigravity(`~/.gemini/config/plugins/crow-memory/`), Kimi Code(`~/.kimi-code/`), Claude Code(`~/.claude/plugins/crow-memory/`), Cursor(`~/.cursor/`), Cline(`~/.clinerules`), Codex(`~/.codex/AGENTS.md`), Zoo Code(`~/.zoo/AGENTS.md`). `generic`은 자동 배포 위치가 없으므로 규칙만 복사하면 됩니다.
- 기존 v1.5 `memory/value_bank.json`을 `crow.db`로 이관하고 `memory/system_prompt.md`를 `<CROW_HOME>/system_prompt.md`로 바이트 단위 그대로 시드합니다(기존 파일은 `--force-prompt` 없이는 덮어쓰지 않음). 실측 검증값: `processed=488, inserted=486, merged=2, skipped_junk=12, errors=0`.
- 덮어쓴 파일은 `*.bak.<timestamp>`로 보존하며, 삭제는 하지 않습니다. 설치 도중 한 도구가 깨져도 나머지는 계속 배포되고 프로세스는 0으로 끝납니다(`Partial install: N/M ...` 줄로 보고).

`crow install --help`로 전체 옵션을 볼 수 있습니다: `--tools`, `--home`, `--deploy-home`, `--no-migrate`, `--force-migrate`, `--src-json`.

### 0.3 훅 4트리거

| 트리거 | 명령 | 동작 |
|---|---|---|
| SessionStart | `crow hook session-start --format text` | 2단 `[User Bias]` 블록 출력. 조건이 충족되면 수면 통합(sleep consolidation)도 자동 실행 |
| UserPromptSubmit | `crow hook pre-invocation --format text` | 프롬프트 해시 기준 1회 주입(`.last_inject.json`) |
| PostToolUse(Shell) | `crow hook post-tool --format text` | 빌드/테스트 결과 자동 기록 (+1.0 / -0.5). 아무 것도 출력하지 않음 |
| 세션 종료(수동) | `crow ingest --key ... --register arch --polarity 1.0` | 핵심 결과 수동 저장 |

`--format`은 `agy` | `claude` | `kimi` | `cursor` | `text` 다섯 개입니다. `agy`와 `claude`는 JSON 봉투를 받고, 나머지는 블록 원문(또는 빈 문자열)을 받습니다. 훅은 어떤 실패 경로에서도 exit 0입니다. Claude Code는 `lastUserInput` 대신 `prompt` 필드를 보내는데, 이 별칭은 의도적으로 허용되고 두 필드가 모두 있으면 `lastUserInput`가 이깁니다.

### 0.4 CLI 한눈에 보기

| 명령 | 하는 일 |
|---|---|
| `crow --version` | `crow 1.5.0` 출력 |
| `crow hook <event> [--format <fmt>]` | 3이벤트 × 5포맷 훅 어댑터. 항상 exit 0 |
| `crow recall --query "..." [--register R] [--domain code\|life\|all] [--top-k N] [--format hint\|bias_block] [--project P] [--strict-project] [--no-stats]` | 메모리 검색 |
| `crow ingest --key "..." --value "..." --register R [--polarity N] [--exit-code N] [--user-edited] [--project P]` | 경험 1건 저장 |
| `crow admin --action A [--args '{...}']` | 관리 작업 8종 |
| `crow migrate [--dry-run\|--apply] [--src-json P] [--src-prompt P] [--home P] [--keep-junk] [--force-prompt] [--force-migrate]` | v1.5 `value_bank.json` 이관 |
| `crow install [옵션]` | 바이너리·모델·어댑터 설치 + 이관 |
| `crow serve-stdio` | stdio MCP 서버 (JSON-RPC 2.0, 프로토콜 `2025-03-26`) |

종료 코드는 계약입니다: `0` 성공, `1` 실행 실패(`{"status":"error","error":"<kind>: <msg>"}`), `2` 사용법 오류(stderr 한 줄, stdout은 비움).

### 0.5 데이터 위치

`~/.crow-memory/` 아래:

```
~/.crow-memory/
├── bin/crow.exe            # 설치된 바이너리 (이것이 <CROW_BIN>)
├── models/
│   ├── blink-multilingual-64M/ # 256차원 다국어 WordPiece 인코더 (mmap, 해시 핀)
│   ├── potion-base-8M/     # 256차원 Model2Vec 영어 인코더 (mmap, 보조)
│   └── manifest.json       # SHA-256 기록
├── crow.db                 # SQLite WAL 데이터베이스 (신경 상태 포함)
├── system_prompt.md        # 검토된 규칙 + [Unreviewed Model Suggestions]
├── backups/                # crow-<tag>-<ts>.db (rotate keeps 10)
├── admin_audit.log         # 관리 작업 감사 기록 (토큰 값은 기록되지 않음)
├── .last_inject.json       # 프롬프트 해시 중복 방지 상태
├── .last_ingest.json       # post-tool 도배 방지 장부
└── .posttool_pending.json  # 실패→수선 인과 쌍 대기열 (신경 가소성)
```

`core/` 디렉터리는 없습니다. Python 모듈을 복사하지 않고 바이너리 하나로 대체했습니다.

### 0.6 검토와 철회

모델이 쓴 규칙은 신뢰하지 않습니다. `admin --action prompt --args '{"action":"append",...}'`는 내용을 정화하고 한 줄로 평탄화한 뒤 400자로 제한해 `system_prompt.md`의 `[Unreviewed Model Suggestions]` 구역에 넵니다. 사람이 `admin prompt approve`를 실행해야 검토된 규칙이 됩니다. 토큰이 없으면 거부됩니다:

```
{"status":"error","error":"ValueError: prompt approve is gated: set the CROW_ADMIN_TOKEN environment variable, then pass its value as args['token']"}
```

잘못 저장된 기억은 `admin --action delete`(단건) 또는 `admin --action purge`(조건 일괄)로 같은 CLI에서 제거합니다. 주입되는 바이어스 블록은 "과거 세션의 참고 맥락"으로만 렌더링되며 새 지시가 아닙니다.

> 1장 이후는 **역사적인 v1.5 MCP 서버 방식**을 설명하는 참고 자료입니다. 네이티브 v1.5.0만 사용한다면 0장만 읽어도 됩니다.

---

## 1. 프로젝트 정체성

**Crow Memory**는 LLM 기반 AI 코딩 어시스턴트를 위한 **외부 시냅틱 메모리 시스템**입니다. MCP(Model Context Protocol) 서버로도, 라이프사이클 훅으로도 쓸 수 있어서, AI 에이전트가 세션 간에 사용자 선호도, 아키텍처 결정, 버그 패턴 등을 기억하고 회상할 수 있게 합니다.

> *"까마귀는 코드를 기억하지 않지만, 그 코드를 작성한 손을 기억한다."*

### 핵심 가치 제안
- **세션 간 기억 유지**: 코딩 스타일, 아키텍처 선호, 버그 인사이트를 영구 저장
- **MCP 표준 기반**: 모든 MCP 호환 AI 코딩 도구(Kimi Code, Claude Code, Cursor, Cline 등)와 통합
- **자가 진화**: 통계적 패턴 감지 → `[Unreviewed Model Suggestions]`에 보관 → 사람이 `admin prompt approve`로 승격 → 시스템 프롬프트 규칙화
- **96개 언어 지원**: 완전한 국제화(i18n)
- **신경 메모리**: Model2Vec 인코더 + Sparse Modern Hopfield + SYNAPSE 시냅스 가소성 + Titans 놀람 + CLS 수면 통합이 하나의 `crow.db` 안에서 동작

---

## 2. 디렉토리 구조

```
Crow Memory/
├── .github/                  # GitHub 메타데이터
├── adapters/                 # 도구별 훅/스킬/규칙 템플릿 (<CROW_BIN> 토큰 사용)
│   ├── antigravity/          # hooks.json, mcp_config.json, plugin.json, rules, skills
│   ├── claude-code/          # hooks, skills
│   ├── cline/                # crow-memory.md, mcp.json.snippet
│   ├── codex/                # AGENTS.md
│   ├── cursor/               # hooks.json, mcp.json, rules
│   ├── generic/              # AGENTS.md (범용)
│   ├── kimi-code/            # AGENTS.md, hooks.toml.snippet, mcp.json.snippet, skills
│   └── zoo-code/             # AGENTS.md
├── docs/                     # 설계·세션 보고서(역사 자료는 보존)
├── i18n/                     # 96개 언어 번역 JSON
├── memory/                   # v1.5 저장소 (git 제외, 역사 아카이브)
├── models/
│   ├── blink-multilingual-64M/ # MIT 다국어 WordPiece 아티팩트 + blink_manifest.json (해시 핀)
│   └── potion-base-8M/       # MIT 선언 Model2Vec 아티팩트 (model.safetensors, vocab.txt, config.json)
├── native_tests/             # C++ 테스트 스위트 (CTest)
│   ├── fixtures/             # legacy_v20.db, MANIFEST.sha256
│   └── src/                  # tier1~4, titans, synapse, sleep 테스트
├── scripts/                  # 검증 유틸리티 (레거시 Python 참고용)
├── src/                      # 네이티브 소스
│   ├── brain/                # crow_simd, crow_encoder, crow_brain, crow_synapse, crow_spread, crow_titans, crow_sleep
│   ├── cli/                  # hooks (훅 어댑터)
│   ├── db/                   # crow_db, crow_recall, crow_ingest, crow_admin, crow_migrate, crow_security
│   ├── install/              # installer (crow install)
│   ├── mcp/                  # mcp_stdio
│   ├── platform/             # crow_platform (Windows UTF-8 argv/콘솔, 원자 쓰기, mmap)
│   ├── text/                 # crow_text, crow_sanitize
│   └── main.cpp              # CLI 디스패처
├── system_prompt.example/    # 프롬프트 템플릿
├── third_party/              # sqlite3.c/h, nlohmann/json.hpp (버전·SHA-256·라이선스 명시)
├── CMakeLists.txt
└── src/version.hpp           # CROW_VERSION "1.5.0"
```

---

## 3. 기술 스택

| 계층 | 기술 | 버전/비고 |
|------|------|-----------|
| 언어 | C++20 | CMake `CMAKE_CXX_STANDARD 20` |
| 빌드 | CMake + Ninja(권장) | `cmake -B build -DCMAKE_BUILD_TYPE=Release` |
| 테스트 | CTest | `ctest --test-dir build --output-on-failure` |
| 저장소 | SQLite (vendored `third_party/sqlite3.c`) | `SQLITE_ENABLE_FTS5`, `SQLITE_THREADSAFE=1`, WAL |
| JSON | nlohmann/json (vendored) | ordered_json (오라클 키 순서 유지) |
| 임베딩 | blink-multilingual-64M (주) + Model2Vec `potion-base-8M` (보조) | 각 256차원, mmap. blink 미설치 홈에서만 potion 사용. 둘 다 없거나 깨졌으면 FNV-1a/splitmix64 해시 투영으로 폴백. 런타임 tokenizer.json/네트워크 없음 |
| 신경 수학 | 자체 구현 | Scalar/AVX2/NEON 런타임 디스패치, float32 |
| 선택 SDK | llama.cpp / ONNX Runtime | `CROW_WITH_LLAMA` / `CROW_WITH_ONNX`, 기본 OFF |

Python은 **빌드·테스트·설치·런타임 어디에도 쓰이지 않습니다.** 루트의 `.py` 파일들은 v1.5 시대의 레거시 참고 자료이며 설치되거나 호출되지 않습니다.

---

## 4. 진입점

| 파일 | 역할 |
|------|------|
| `src/main.cpp` | CLI 디스패처: `hook` / `recall` / `ingest` / `admin` / `migrate` / `install` / `serve-stdio` / `--version` |
| `build/crow` (`crow.exe`) | 유일한 실행 진입점 |
| `src/cli/hooks.cpp` | 3이벤트 × 5포맷 훅 어댑터 (항상 exit 0) |
| `src/install/installer.cpp` | `crow install`: 바이너리·모델·어댑터·이관 |
| `src/mcp/mcp_stdio.cpp` | stdio MCP 서버 (3도구 + 2프롬프트) |
| `native_tests/` | 네이티브 CTest 스위트 20개 엔트리(제품 18 · 연구 2). `--surface all\|product\|research`로 선택하며, 필터 없는 실행은 둘 다 돌립니다. 연구 표면에는 의미 품질 목표 2건과 `--deep` 미구현 계약 2건이 빨강으로 남아 있습니다(제품 완료 게이트 아님). |

---

## 5. 아키텍처

```
AI 코딩 도구 (Kimi Code / Claude Code / Cursor / Cline / Codex / Zoo Code / AGENTS.md 에이전트)
  |
  |-- SessionStart ------> crow hook session-start --format text
  |-- UserPromptSubmit --> crow hook pre-invocation --format text   stdin JSON -> stdout
  |-- PostToolUse ------> crow hook post-tool --format text          (무음 자동 기록)
  |                                             |
  |                                  crow (단일 프로세스)
  |                                    ├─ recall()      텍스트 점수 + 신경 활성화
  |                                    ├─ ingest()      병합/시맨틱 업서트/축출 + 신경 쓰기
  |                                    ├─ bias_block() 2계층 텍스트 블록
  |                                    └─ admin()       8개 액션
  |                                             |
  |                                  ~/.crow-memory/crow.db
  |                                    ├─ memories / memories_fts        (v2.1 텍스트 스키마)
  |                                    ├─ key_vec / val_vec / surprise   (신경 컬럼)
  |                                    ├─ synapses / register_state / brain_meta
  |                                    └─ entry_evolve_hits
  |
  '-- 선택적 stdio JSON-RPC ---> crow serve-stdio   (클라이언트가 띄우고 끔, 소켓 없음)
```

### 5.1 신경 계층 다섯 가지

| 메커니즘 | 파일 | 하는 일 |
|---|---|---|
| 인코더 (blink 주 / potion 보조) | `src/brain/crow_encoder.cpp` | 텍스트 → 256차원 float32. 주: `blink-multilingual-64M`(추가 토큰 최장 일치, 레퍼런스 소문자화, FixedLength(100) 전처리, WordPiece, 1024조각 상한, 평균 풀링 + L2). 보조: `potion-base-8M`(blink 미설치 홈 전용). safetensors 직접 파싱, 읽기 전용 mmap. 고정 아티팩트(`vocab.txt`/`vocab.index` 등)에서만 어휘를 읽고 `tokenizer.json`과 네트워크는 쓰지 않음. 없거나 깨졌거나 비정상 값이면 해시 투영으로 폴백하고 사유를 기록 |
| Sparse Modern Hopfield | `src/brain/crow_brain.cpp` | alpha=1.5 entmax로 앵커를 뽑는 연상 기억. 적응형 beta = clamp(1/(var(z)+1e-6), 1, 64), 최대 3회 반복, 에너지 비증가 보장. 온라인 센터링 EMA 0.02 |
| SYNAPSE 시냅스 가소성 | `src/brain/crow_synapse.cpp` | Oja(eta=0.05, 클램프 [0,1]), STDP(A+=0.35/tau+=900s, A-=0.15/tau-=1800s), temporal(eta=0.02), co-fire. 정확히 2홉 LIF 확산(leak=0.55), fan 지수 0.5, k-WTA=8. 활성화 = min(0.35*anchor + 0.25*spread, 0.60) |
| Titans 놀람 | `src/brain/crow_titans.cpp` | 256→256→256 tanh MLP, Huber delta=1, lr=0.01, momentum=0.9, gradient clip=1.0, 망각 clamp [0.0002,0.2], 시드 0xC0FFEE. 16이벤트마다 체크포인트. 명시적 ingest는 항상 저장되고 놀람은 중요도/시냅스만 조절 |
| CLS 수면 통합 | `src/brain/crow_sleep.cpp` | 코사인 0.82 클러스터, 최소 3멤버·2세션 버킷, 30일 지난 가중치 0.02 미만 가지치기, 스펙트럴 캡 0.35. `admin --action evolve`는 항상 전체 통합 실행 |

### 5.2 신경 승인 계약 (정직한 점수)

- 텍스트 유사도 = `0.5 × 토큰 코사인 + 0.5 × 역BM25`(CJK는 바이그램 TF-IDF). 텍스트 후보는 기존처럼 **0.35 이상**이어야 합니다.
- 신경 전용 행은 활성화 **0.55 이상** 또는 확산 **0.45 이상**일 때 최대 **2행**까지 추가로 surfaced 됩니다.
- 추가된 행도 **진짜 자신의 텍스트 유사도/신뢰도**를 그대로 보고합니다(0.35 아래여도 숨기지 않음). 새 공개 필드를 만들거나 점수를 꾸미지 않습니다.
- 최종 정렬 = `(실제 텍스트 유사도 + 활성화) × 중요도 계수 × 프로젝트 계수`. 내림차순, 동점이면 `entry_uid` 오름차순.
- `CROW_BRAIN=0`이면 모든 신경 동작이 꺼지고 레거시 텍스트 전용 동작이 그대로 복원됩니다(오라클 테스트용).
- 의미 증거는 **모든 회상**에서 읽힙니다(단어 겹침이 0이어도). 디코드된 값 벡터는 `(DB 경로, ReadState, blob)` 키 캐시에 저장되어 회상마다 재디코드하지 않고, 기억이 바뀌면 자동 무효화됩니다. 절대 하한 `0.31`과 near-twin 베토를 통과한 행만 신경 후보로 들어갑니다.

### 5.4 다국어 회상과 의미 품질 (2026-11-27/28 대개편)

- **유니코드 정규화(범용 규칙):** NFC + 단순 소문자(독일어 `ß` 보존, `Straße` != `Strasse`), 터키어 `İ`/`ı` 규칙, 아랍어 타트윌·모음 기호 제거(샤다/함자 보존), 결합 기호는 현재 단어에 귀속, 띄어쓰기 없는 문자(한·중·일·태·라오·전통 몽골어)는 유니그램+바이그램.
- **채널 라우팅:** ASCII 전용 질의는 FTS5 그대로, 비ASCII 띄어쓰기 질의는 저장된 토큰 기반 BM25 단일 권위(`unicode61` 결합 기호 결함 우회), 무띄어 채널은 바이그램 IDF, 혼합은 행별 최대값 병합.
- **의미 품질 실측(고정 코퍼스 15개 언어 × 5기억):** 정확 단어 회상 75/75, 오답 회피 39/39는 기준 충족. 바꿔 말하기 **10/75**(연구 목표 68/75, 제품 하한 8/75), 언어 간 **28/75**(연구 목표 60/75, 제품 하한 28/75)는 **연구 목표 미충족**이며 해당 연구 테스트는 빨강으로 남습니다. 정적 평균 풀링의 구조적 한계(어순·부정·문맥 뜻을 모델링 못함)가 원인이고, 기준을 낮추거나 면제하지 않았습니다. 2026-12-01 제품 우선 마감에서 제품 게이트와 연구 트랙을 분리했습니다: 제품 표면은 측정된 no-regression 값(8/75, 28/75)만 단언하고 "68/75 미달"을 출력하며, 연구 표면이 원래 목표를 계속 검증합니다. 측정 규모는 언어당 5건의 스모크이며 통계적 일반화가 아닙니다.
- **파트너 유틸리티(합성 평가):** 37개 시나리오에서 목표 기억 표면화 **36/37 (97.3%)**, 질의 직접 일치 **32/37 (86.5%)**, 미검출 1건은 한국어 교차언어(`bg-04`). `CROW_NO_MODEL=1` 결정론적 해시 인코더로 돌린 합성 평가이며 실제 사용자 일반화가 아닙니다.
- **문맥 인코더 검토 결과:** bge-m3 60/70·정밀도 2건 위반·p50/p95 148/332ms로 게이트 미달. 256차원 정책은 더 나쁨. 따라서 두 번째 벡터 공간과 ONNX 의존성을 도입하지 않았습니다.
- **마이그레이션:** 예전 DB의 토큰은 모델 없이 원자적으로 재생성되고(훅만으로도 1회 가능), 인코더가 바뀌면 벡터 전체를 한 트랜잭션으로 재생성합니다. 실패/미완료 상태에서는 신경만 멈추고 텍스트 저장·회상은 계속됩니다(상세: `CROW_MEMORY_ARCHITECTURE.md` §2.16-2.18).
- **토크나이저 세대(U4a `tokenizer_version` `"2"`→`"3"`):** 현재 빌드는 `"3"`(grapheme-cluster 토크나이저)을 씁니다. `"2"`는 은퇴한 T1 세대로 **마이그레이션 대상**이며 원자적으로 `"3"`으로 재작성됩니다(모델 불필요, 훅만으로 가능, 실패 시 롤백). 그 외 값(`"1"`, `"4"`, `"v9"`, 정수 3 등)은 **foreign**으로 판정되어 저장 바이트를 절대 덮어쓰지 않고, **신경(의미) 채널만 꺼진 채** 텍스트 저장·단어 기반 회상·훅(exit 0)은 계속 동작합니다. 재임베딩은 모든 벡터를 다시 쓰고 시냅스·중심점을 지우므로 남의 세대 DB에는 시도하지 않습니다.
- **복구 후 스키마 자기 복구:** `backup recover`가 모든 페이지를 교체한 직후, 한 트랜잭션으로 누락 컬럼/객체를 재적용합니다. FTS 재색인은 인덱스 테이블이 없을 때만 수행하고, 최신 백업이면 전부 no-op입니다. 읽기 캐시는 heal 전에 무효화됩니다.

### 5.3 데이터 흐름

1. 세션 시작 → `hook session-start` → 빈 쿼리로 2계층 블록 렌더 → 주입. 조건이 충족되면(신규 에피소드 32개 이상 + 마지막 통합 24시간 경과) 수면 통합이 5ms 예산 안에서 먼저 돌고, 실패해도 훅 출력과 종료 코드는 그대로입니다.
2. 프롬프트 제출 → `hook pre-invocation` → `lastUserInput`(Claude는 `prompt`)를 쿼리로 블록 렌더. 같은 프롬프트 해시가 `.last_inject.json`에 있으면(`invocationNum != 1`) 주입을 건너뜁니다. 블록이 비면 아무 것도 기록하지 않습니다.
3. 셸/빌드 도구 실행 → `hook post-tool` → 명령이 빌드/테스트처럼 보이면(`ctest`, `cmake`, `ninja`, `make`, `cargo`, `npm`, `tsc`, `test*`, `build*` 등) exit 상태를 뽑아 `context` 행을 자동 기록합니다. 성공 +1.0, 실패 -0.5(마지막 stderr 줄 포함). 같은 성공은 1시간(`GRACE_SECONDS`) 안에 한 번만 기록됩니다. 놀람이 0.15 미만인 반복은 쓰지 않고 버립니다(훅 출력·종료 코드 불변).
4. 경험 저장 → `crow ingest` → 정화 → 시맨틱 업서트(같은 레지스터·같은 극성 부호·토큰 코사인 0.90 이상이면 병합) → 축출 정책(감쇠된 실효 중요도 순, 1시간 유예 보호, 레지스터당 최소 15행 유지). `bug`/`life_avoid`의 부정 기억은 자동 퇴물 처리(`polarity_net <= -1.0`)에서 면제되고, 이미 보관(archive)된 행은 부정 병합으로 다시 살아나지 않습니다.
5. 진화 → `admin --action evolve` → 후보 규칙은 `[Unreviewed Model Suggestions]`에만 적재 → 사람이 `admin prompt approve`로 승격. 수면 통합이 승격한 `[sleep] ` 접두 행은 다음 클러스터링에서 제외되어 자기 자신을 다시 삼키지 않습니다.

### 5.4 수동 저장/회상 관례 (철학·작업·교훈)

자동 훅은 빌드 결과와 프롬프트만 다룹니다. 사용자가 중요하다고 판단한 내용은 직접 넣습니다. 레지스터 선택이 결과의 수명을 결정합니다.

| 무엇 | 레지스터 | 반감기 | 예시 |
|------|----------|--------|------|
| 일하는 원칙·판단 기준 | `life_phil` | 180일 | `ingest --key "완료의 기준" --value "검증까지 끝나야 완료" --register life_phil --polarity 1.5` |
| 구조적 결정 | `arch` | 60일 | `ingest --key "빌드 명령" --value "cmake -B build && cmake --build build" --register arch --polarity 1.0` |
| 진행 중 맥락 | `context` | 7일 | `ingest --key "이번 주" --value "문서 정리 중" --register context --polarity 0.5` |
| 실패 교훈 | `bug` / `life_avoid` | 60일 | `ingest --key "재설치" --value "완전 종료 후 재시작 필요" --register bug --polarity -1.0` |

회상은 `--domain`(code/life/all)과 `--register`로 좁힙니다. `--format bias_block`은 사람이 읽는 블록을 돌려줍니다. 유사도 0.35 미만이면 `[]`가 나오는데, 이는 고장이 아니라 "확신할 만한 기억이 없다"는 뜻입니다. 같은 단어로 저장하고 같은 단어로 물어야 잘 나옵니다(의미 연상 한계는 §5.2).

### 5.5 백업과 복구

```bash
crow admin --action backup --args '{"action":"create","tag":"before-upgrade"}'   # 생성
crow admin --action backup --args '{"action":"list"}'                            # 목록
crow admin --action backup --args '{"action":"rotate"}'                          # 최근 10개만 유지

# 복구: src는 반드시 <CROW_HOME>/backups/ 안의 "절대 경로"여야 합니다 (파일 이름만 주면 거부됨)
crow admin --action backup --args '{"action":"recover","src":"<CROW_HOME>/backups/crow-before-upgrade-<ts>.db","token":"<CROW_ADMIN_TOKEN>"}'
```

- 백업은 SQLite 백업 API로 페이지 일관성 스냅샷을 뜨고 `system_prompt.md`도 함께 복사합니다.
- 복구는 토큰 게이트이며, `src`는 **절대 경로**로 주고 `<CROW_HOME>/backups/` 안에 있어야 합니다. 파일 이름만 주거나 `..`로 빠져나가거나 다른 드라이브를 가리키면 `recover 'src' must live inside <home>/backups`로 거부됩니다.
- 복구 전 현재 DB를 `crow.db.bak.<타임스탬프>`로 보존합니다(`guard` 필드).
- 복구 직후 FTS/스키마 자기 복구가 한 트랜잭션으로 실행됩니다. 복구한 이미지가 구버전(no `tokens` / no `key_vec`)이면 필요한 DDL만 적용되고, 최신 백업이면 전부 no-op입니다.
- 복구 후 `admin --action diagnostics`의 `total_rows`가 백업 시점 값과 같은지 확인하세요.

---

## 6. 핵심 모듈

### `src/db/crow_db.cpp` — 엔진
- SQLite WAL + FTS5. 8개 레지스터, 부호 있는 `polarity_net`, 반감기 실효 중요도, 유예 보호(1시간) + 레지스터 쿼터(15), 시맨틱 업서트(토큰 코사인 0.90), 2단 바이어스 블록.
- v2.0 데이터베이스를 열면 `tokens` 컬럼에 대한 **딱 한 번의** ALTER TABLE이 실행됩니다. 그 이후의 읽기 경로는 쓰기 트랜잭션을 열지 않고 부족한 값을 메모리에서推导합니다.
- 쓰기 경로는 짧은 `BEGIN IMMEDIATE`. 훅은 busy_timeout 250ms 후 실패해도 exit 0, 관리/이관은 5000ms.
- API: `recall()`, `ingest()`, `bias_block()`, `admin()`(diagnostics / drift / prompt / backup / evolve / project_info / delete / purge), `rebuild_from_bank()`, `stats()`.
- 점수: `0.5×토큰 코사인 + 0.5×BM25` → 반감기 감쇠 → 중요도(최대 ×1.15) → 프로젝트 보정, `SIM_CUTOFF` 0.35. 신경 활성화는 가산 항으로만 관여합니다.

### `src/cli/hooks.cpp` — 훅 어댑터
- `hook session-start|pre-invocation|post-tool` (`--format agy|claude|kimi|cursor|text`).
- 훅은 항상 exit 0이며 빈 stdin·깨진 JSON·잠긴 DB·없는 모델·예외를 모두 견딥니다.
- `.last_inject.json` 필드: `conversationId` / `invocationNum` / `input_sha256` / `conversations`(LRU 20) / `updated_at`. `.last_ingest.json`은 `register|sha256(key)[:16]` → unix timestamp, TTL 86400. Python이 쓴 파일과 네이티브가 쓴 파일은 바이트 단위로 호환됩니다.

### `src/mcp/mcp_stdio.cpp` — 선택형 stdio MCP
- newline-delimited JSON-RPC 2.0 (프로토콜 `2025-03-26`), 서버 이름 `crow-memory`, 도구 3개(`crow_recall`/`crow_ingest`/`crow_admin`) + 프롬프트 2개(`crow_memory_bias`/`crow_evolved_rules`).
- 프레임 상한 8 MiB / 깊이 1000. 한 프레임이 나쁘면 `-32700`를 돌려주고 루프는 계속 돕니다.

### `src/db/crow_migrate.cpp` — v1.5 이관
- `value_bank.json` → `crow.db`, `system_prompt.md` 바이트 단위 복사(기존 파일은 `--force-prompt` 전까지 보존).
- `--dry-run` / `--apply` 중 하나가 필요합니다. 지문(fingerprint) 가드로 재설치가 같은 이관을 반복해도 행 가중치를 다시 바꾸지 않습니다.
- 보고 키: `{processed, inserted, merged, rejected, skipped_junk, skipped_invalid, errors, per_register, prompt{...}, fingerprint{...}}`.

### `src/text/crow_text.cpp` + `crow_sanitize.cpp` — 텍스트와 정화
- 토크나이저(ASCII 단어 + CJK/한글/타이 유니그램·바이그램), `token_cosine()`, `smart_truncate()`(기본 500자, 문장 경계 절단, `CROW_HINT_MAX_CHARS` 오버라이드에 450 하한).
- `scrub_text()` / `project_slug()`: 카오모지·이모지·한글 자모 run을 정화하면서 C++ 코드·URL·식별자·한글을 보호합니다. 정화 후 비면 입력을 거부하고 메모리를 건드리지 않습니다.

### `src/db/crow_security.cpp` — 인간 게이트와 감사
- `CROW_ADMIN_TOKEN`은 사람만 가지고 있고 `args["token"]`으로 전달됩니다. 프로세스는 그 변수를 읽을 수 없어 모델이 자기 룰을 승격할 수 없습니다. 전제의 한계: 셸 접근이 있는 에이전트는 환경 변수를 읽을 수 있으므로 이 게이트는 워크플로 통제이지 샌드박스가 아닙니다.
- 감사 로그(`admin_audit.log`)는 `ISO-ts action sha1(detail) key=value ...` 형태이며 토큰 값을 지우고(redact) 토큰처럼 보이는 필드는 아예 버립니다. 감사 실패가 작업을 막지는 않습니다.

### `src/install/installer.cpp` — 설치기
- 8개 툴 타깃 고정 순서: generic, antigravity, kimi-code, claude-code, cursor, cline, codex, zoo-code.
- 마커 블록(`# >>> crow-memory hooks v2 >>>` 등)으로 병합하므로 재실행해도 두 번째 블록이 붙지 않습니다.
- Cursor `hooks.json` 합성에서는 자기 항목을 명령 문자열로 인식해 제자리 교체합니다. 레거시 `crow_cli.py` 표기와 네이티브 `crow[.exe] hook ...` 표기를 모두 인식해서 Python 시대 설치가 중복 훅 없이 업그레이드됩니다.

---

## 7. 데이터 저장소

| 파일 | 포맷 | 설명 |
|------|------|------|
| `<CROW_HOME>/crow.db` | SQLite WAL | `memories` + FTS5 + 신경 컬럼/테이블 전부를 담는 유일한 저장소 |
| `<CROW_HOME>/models/blink-multilingual-64M/` | safetensors + txt + index + json | 256차원 다국어 인코더 아티팩트(읽기 전용 mmap, `blink_manifest.json` 해시 핀) |
| `<CROW_HOME>/models/potion-base-8M/` | safetensors + txt + json | 256차원 영어 인코더 아티팩트(보조, 읽기 전용 mmap) |
| `<CROW_HOME>/models/manifest.json` | JSON | 설치된 모델 파일별 이름·바이트·SHA-256·검증 결과 |
| `<CROW_HOME>/system_prompt.md` | Markdown | 검토된 규칙 + `[Unreviewed Model Suggestions]` |
| `<CROW_HOME>/backups/` | SQLite 사본 | `admin --action backup`, rotate은 10개 유지 |
| `<CROW_HOME>/.last_inject.json` | JSON | 프롬프트 해시 중복 방지 |
| `<CROW_HOME>/.last_ingest.json` | JSON | post-tool 장부 |
| `<CROW_HOME>/.posttool_pending.json` | JSON | 실패→수선 인과 쌍 대기열(최대 64항목) |
| `<CROW_HOME>/admin_audit.log` | 텍스트 | 관리 작업 감사 기록 |
| `memory/*` (저장소) | safetensors/JSON | v1.5 역사 아카이브. 현재 엔진은 읽지 않음 |

---

## 8. 환경 변수

| 변수 | 기본 | 의미 |
|------|------|------|
| `CROW_HOME` | `~/.crow-memory` | 데이터 홈. 모든 테스트가 이를 재정의합니다 |
| `CROW_DEPLOY_HOME` | 사용자 홈 | 어댑터 배포 루트(`crow install`용) |
| `CROW_ADMIN_TOKEN` | 미설정 | 토큰 게이트 액션에 필요. 로그에 남지 않음 |
| `CROW_HINT_MAX_CHARS` | 500 | 힌트 클립 길이. 잘못된 값은 기본값으로, 450 하한은 항상 적용 |
| `CROW_DEBUG` | 미설정 | 설정하면 진단과 삼켜진 실패가 stderr로만 출력 |
| `CROW_BRAIN` | 1 | `0`이면 레거시 텍스트 전용 동작 |
| `CROW_NO_MODEL` | 미설정 | 설정하면 해시 인코더로 고정 |
| `CROW_TEST_NOW` | 미설정 | 테스트 전용 결정론적 타임스탬프 |
| `CROW_SRC_JSON` | — | `crow install`의 이관 소스 후보 |
| `CROW_WITH_LLAMA` / `CROW_WITH_ONNX` | OFF | CMake 옵션. ON이면 `CROW_LLAMA_ROOT` / `CROW_ONNX_ROOT` 필수 |

---

## 9. 개발 환경 설정

```bash
# 빌드 (Ninja 권장, VsDevCmd/vcvars64 선행)
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release

# 테스트 (100% 통과, 스킵 0개, 네트워크 불필요)
ctest --test-dir build --output-on-failure

# 설치 (임시 홈을 지정하면 실제 메모리를 건드리지 않습니다)
export CROW_HOME="$HOME/.crow-memory-smoke"
build/crow install --tools kimi-code --home "$CROW_HOME"

# 수동 스모크
build/crow ingest --key "smoke" --value "native cli works" --register arch --polarity 1.0
build/crow recall --query "smoke" --domain code --top-k 1
build/crow admin --action diagnostics
echo '{"invocationNum":1,"lastUserInput":"hello"}' | build/crow hook pre-invocation --format text
```

### 9.1 v1.5 레거시 (역사 참고, 실행 비권장)

```bash
# 레거시 Python 코드는 참고용으로만 남아 있습니다. 설치되거나 호출되지 않습니다.
pip install -r requirements.txt
python crow_mcp_server.py --transport dual      # 포트 9020/9021, 레거시 MCP 서버
```

레거시 자동 시작(Windows Startup 폴더의 `Crow_Memory_SSE.bat`, Task Scheduler `CrowMemoryAuto`, `start_crow_sse.bat`)은 v1.5.0에서 불필요합니다. `crow install`은 "Next steps"에 이 등록을 끄라고 안내합니다.

---

## 10. 관련 문서

| 문서 | 위치 |
|------|------|
| 상세 아키텍처 | CROW_MEMORY_ARCHITECTURE.md |
| 에이전트 통합 | AGENTS.md |
| 버전 히스토리 | CHANGELOG.md |
| 프로젝트 개요 | README.md |
| 구현 계획 | docs/261125_0001_session_crow-brain-v2-native/implementation-plan.md |
| 라이선스 | LICENSE |

---

> 이 문서는 `docs/PROJECT_CONTEXT.md`에 위치하며, 프로젝트 구조 변경 시 함께 갱신되어야 합니다.
