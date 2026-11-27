# Crow Memory 뇌 모방 뉴럴 메모리 아키텍처 연구 및 5대 진화 제안서 (Native C++20 Edition)

> **작성일**: 2026-11-25  
> **목표 버전 / 저장소**: `v1.5.0` (고정) · `https://github.com/myk1yt/crowmemory` (GitHub ID: `myk1yt`)  
> **타겟 런타임**: **100% Native C++20 (Zero-Python)** — 내장 SQLite3 (`sqlite3.c` + `FTS5`) + SIMD(AVX2/NEON) 단일 실행 바이너리 (`crow` / `crow.exe`)  
> **문서 목적**: (1) 기존 Python 임베딩·헤비안 엔진이 텍스트 기반(SQLite FTS5)으로 대체된 근본 원인 규명, (2) 인간의 뇌 신경과학에 기반한 **5가지 차세대 뉴럴 메모리 아키텍처 제안 및 심층 비교**, (3) **Python을 완전히 배제한 Native C++20 기반 최종 권장 아키텍처(`Crow Brain v2`)** 제시, (4) 후속 **AI 코딩 에이전트가 즉시 C++20 구현·테스트·문서화까지 완료할 수 있는 기술 핸드오프 명세서** 제공.

---

## 1. 핵심 요약 (Executive Summary)

먼저 가장 중요한 결론부터 분명히 짚고 넘어갑니다.

**기존 Crow Memory의 임베딩/헤비안 모델이 폐기된 이유는 "인간의 뇌를 흉내 낸 뉴럴 메모리"라는 아이디어 자체가 틀렸기 때문이 아닙니다.**  
코드베이스(`crow_core.py`, `core/crow_db.py`, `CROW_MEMORY_AI_AUDIT_AND_EVOLUTION_SPEC.md`, `reports/research-core-engine-report.md`)와 Git 이력(`f13c665`, `54db7e5`, `37354ab`)을 정밀 해부한 결과, 전환은 서로 다른 **두 가지 원인**이 겹치며 발생했습니다.

1. **구현상의 치명적 수치·논리 버그 4종**: 레거시 `crow_core.py`의 헤비안 행렬 학습이 `float16` 언더플로우, 평균 중심화 부재로 인한 Rank-1 스펙트럼 붕괴(96.0%–99.4%), 실패 기억이 회상되지 않는 부호 반전 역설(Sign Inversion Paradox), 감쇠 없는 중요도 폭주(Importance Ratchet)로 사실상 마비되어 있었습니다. 이는 **모두 수학적으로 수정 가능한 구현 버그**였습니다.
2. **Python 런타임 & 서버리스 전환 과정의 콜드스타트 타협**: 사용자가 *"별도 파이썬 서버를 수동 실행하지 않는 간편한 플러그인"*을 원하면서 단명(short-lived) CLI Hook 환경(`timeout=10s`, 테스트 기준 `<40ms` 콜드 엔진 / `<500ms` CLI)으로 전환되었고, 3~4초가 걸리는 `torch` + `sentence-transformers`와 Python 인터프리터 자체 기동 비용(`~140ms`), 그리고 `python -S -E` 심(shim) 충돌을 피하려다 **뉴럴 엔진 전체를 덜어내고 SQLite FTS5 BM25 + 단어/바이그램 코사인 유사도(`core/crow_db.py`, `core/crow_text.py`)로 대체하는 과도한 단순화**가 일어났습니다.

그 결과 현재 `v1.5.0`은 안정적이고 빠르지만, 유의어·개념 연상·한↔영 교차언어 회상·다중 홉 인과 추론을 전혀 수행하지 못하는 **"감쇠 기능이 달린 키워드 메모장"**이 되어버렸습니다.

### 왜 **100% Native C++20 (Zero-Python)** 전환이 결정적 돌파구인가?
이번 재설계에서 **Python 런타임을 완전히 제거하고 단일 C++20 네이티브 바이너리(`crow` / `crow.exe`)로 재구축**하면 두 가지 혁신이 동시에 일어납니다.
- **콜드스타트 병목의 영구 소멸**: Python 인터프리터 기동 시간(`~140ms`)과 `pip`/`venv`/`python -S -E` 의존성 지옥이 사라져, CLI Hook 콜드스타트가 **`< 5 ms`** 수준으로 떨어집니다.
- **밀리초 미만(Sub-millisecond) 진짜 뇌 연산**: SIMD(AVX2/NEON) 벡터 연산, `mmap` 기반 정적 임베딩 테이블, 내장 `sqlite3.c`(WAL + FTS5)가 하나의 바이너리 안에서 동작하므로, 단명 CLI Hook 안에서도 **해마 어트랙터 수렴 + 확산 활성화 + 놀라움 게이트**를 여유 있게 실행할 수 있습니다.

| 제안 번호 | 아키텍처 명칭 | 모방하는 뇌 메커니즘 | Native C++20 핵심 강점 |
| :--- | :--- | :--- | :--- |
| **제안 1** | **Sparse Modern Hopfield + Oja/STDP** | 해마 CA3 연상 어트랙터 & 인과적 시냅스 가소성 | 기존 `crow_core.py`의 정통 진화형. $\alpha$-entmax 수렴, `< 0.5–2 ms` SIMD CPU, 환각 0% |
| **제안 2** | **Titans / MIRAS 테스트-타임 뉴럴 메모리** | 도파민 놀라움(Surprise) 게이트 & 적격 흔적(Momentum) | 실시간 예측 오차 기반 중요도 판별, 반복 빌드 노이즈 자동 필터링 (`< 0.2–1 ms`) |
| **제안 3** | **CLS 이중기억 시스템 (HippoRAG 2 / Larimar)** | 해마(빠른 일화 기억) + 신피질(느린 수면 통합) | 각성(실시간 무지연 기록)과 수면(세션 종료 후 개념 추상화·가지치기)의 완전 분리 |
| **제안 4** | **Kanerva SDM + HDC/VSA 초차원 분산 기억** | 소뇌/대뇌피질 10,000차원 분산 벡터 기호 연산 | `< 0.2 ms` 하드웨어 `std::popcount`/AVX2 초고속 회상, `역할 ⊗ 값` 대수적 합성 |
| **제안 5** | **SYNAPSE 뉴럴 시냅스 그래프 + LIF/CfC** | 측억제·팬 효과(Fan Effect) 기반 확산 활성화 & 연속시간 뉴런 | **최고 수준의 뇌 모방성 + 설명 가능성**. 불규칙 $\Delta t$ 처리, 다중 홉 인과 연상 (`0.5–3 ms`) |

### 최종 권장안: `Crow Brain v2` (Native C++20 · 제안 5 중심 3계층 하이브리드 아키텍처)
본 연구의 최종 권장은 **제안 5(SYNAPSE 확산 활성화 + LIF/CfC 연속시간 역학)를 중심 뼈대**로 삼고, 여기에 **제안 1(Sparse Modern Hopfield + Oja/STDP)**의 에너지 기반 연상 완성, **제안 2(Titans Surprise Gate)**의 도파민 놀라움 게이트, **제안 3(CLS Awake/Sleep)**의 수면 통합, 그리고 **Zero-Python 네이티브 감각 피질(`mmap` Model2Vec + 선택적 `llama.cpp`/ONNX C++ API)**을 결합한 **단일 C++20 바이너리 + 단일 SQLite(`crow.db`) 뇌 모방 엔진**입니다.

---

## 2. 근본 원인 해부: 기존 임베딩 모델은 왜 실패했고, 왜 텍스트로 바뀌었는가?

새로운 C++20 뇌를 설계하기 전에, 과거 Python 엔진(`crow_core.py`)이 왜 실패했는지 그리고 현재 엔진(`core/crow_db.py`)이 왜 메모장처럼 동작하는지를 코드와 실측 데이터를 통해 정확히 진단해야 합니다.

### 2.1 현재 상태 (`v1.5.0` Serverless): 왜 "메모장"처럼 느껴지는가?

2026-11-24 커밋(`f13c665`, `54db7e5`, `37354ab`)으로 구축된 현재 엔진은 외부 의존성 제로(Python 3.11+ 표준 라이브러리 전용)를 목표로 재작성되었습니다.

- **저장 구조 (`core/crow_db.py#L58-L94`)**: `~/.crow-memory/crow.db` 단일 SQLite WAL 파일에 평문 `key_text`, `value_text`, `tokens`(공백 구분 사전 토큰화 문자열), `memories_fts` (`FTS5`, `tokenize='unicode61'`), `entry_evolve_hits` 테이블만 존재합니다. **벡터도, 임베딩도, 시냅스 행렬도, 뉴런 간 연결 엣지도 전혀 없습니다.**
- **토큰화 및 회상 수식 (`core/crow_text.py#L51-L112`, `core/crow_db.py#L402-L480`)**:
  - 영문/숫자(`[a-z0-9]+`)와 비공백 문자(한글/CJK)의 1-gram + 2-gram(바이그램)만 추출하는 순수 어휘(Bag-of-Words/n-gram) 토크나이저입니다.
  - ASCII 토큰이 포함된 질의는 `sim = 0.5 * token_cosine + 0.5 * bm25_norm`으로 점수를 매기고, 순수 한글/CJK 질의는 후보군 내 바이그램 TF-IDF 코사인 유사도로 폴백합니다. `sim < SIM_CUTOFF (0.35)`이면 무조건 탈락합니다.
- **결과적 한계**:
  1. **유의어/개념 연상 불가**: `"메모리 누수 방지"`로 저장된 기억을 `"OOM 크래시 원인"`이나 `"heap allocation leak"`로 질의하면 단어 겹침이 없어 `sim < 0.35`로 버려집니다.
  2. **한↔영 교차언어 단절**: 한국어로 질문하고 영어로 저장된 아키텍처 규칙을 떠올리는 인간의 연상 작용이 불가능합니다.
  3. **시냅스 인과 연결 부재**: 기억 A(특정 에러)와 기억 B(그 에러를 고친 설정 변경)가 서로 연결되어 연쇄적으로 떠오르지 않고, 매번 독립된 텍스트 행을 문자열 매칭으로 검색합니다. 즉, **반감기 감쇠(7일/60일/180일)가 달린 고급 키워드 검색기**에 불과합니다.

### 2.2 레거시 엔진 (`v1.5`, `crow_core.py`): 무엇이 있었고, 왜 망가졌는가?

리포지토리 루트에 보존된 레거시 `crow_core.py`는 실제로 꽤 야심 찬 벡터 공간 헤비안(Hebbian) 연상 메모리였습니다.

- **구조**: `nomic-ai/nomic-embed-text-v1.5`(768차원) 임베딩을 고정 랜덤 가우시안 행렬 `proj_W` (`4096 × 768`, `N(0, 0.01)`, `float16`)로 4096차원에 투영한 뒤, 8개 레지스터별 `float16` 시냅스 행렬(`memory/crow.bin`, 약 `134 MiB`)에 EMA 헤비안 학습($S \leftarrow \lambda S + (1-\lambda)\cdot\text{polarity}\cdot k v^T$)을 적용하고, 회상 시 $r = S^T q$를 구해 `memory/value_bank.json`(500슬롯, `3.89 MiB`)과 코사인 매칭하는 구조였습니다(`crow_core.py#L120-L131`, `#L493-L505`, `#L845-L895`).

그러나 `CROW_MEMORY_AI_AUDIT_AND_EVOLUTION_SPEC.md`와 `reports/research-core-engine-report.md`의 라이브 진단 결과, 이 엔진은 **"뉴럴 메모리라서"가 아니라 다음 4가지 치명적 구현 버그 때문에 붕괴**되어 있었습니다.

1. **`float16` 서브노멀 언더플로우 (`crow_core.py#L500-L502`)**:
   - `4096 × 4096` 정규화 벡터의 외적($k v^T$) 원소 크기는 약 $1/4096 \approx 2.44\times 10^{-4}$이며, 여기에 $(1-\lambda)=10^{-4}$(`style`, `life_pref`)를 곱하면 업데이트 크기가 $\sim 2.44\times 10^{-8}$가 됩니다. 이는 IEEE-754 `float16`의 최소 표현 단위/반올림 한계($2.98\times 10^{-8}$)보다 작아 `.astype(np.float16)` 시 **학습량 대부분이 `0`으로 소실**되었습니다.
2. **Rank-1 스펙트럼 붕괴 (96.0%–99.4% 단일 방향 쏠림)**:
   - `nomic-embed-text-v1.5` 벡터는 원점을 중심으로 분포하지 않고 한쪽 원뿔(anisotropic cone)에 몰려 있습니다. 평균 중심화(mean-centering)나 직교 감쇠 없이 동일 패턴을 최대 280회 반복 주입(`ingest_count`)한 결과, 8개 중 7개 행렬의 에너지가 단 하나의 특이벡터(Rank-1)에 96.0%~99.4% 집중되었습니다(`bug_S` 99.4%, `arch_S` 99.0%, `context_S` 98.1%).
   - 게다가 스펙트럼 클리핑 임계치(`MAX_SV = 2.0`)는 실제 최대 특잇값 $s_0 \in [0.00085, 0.5096]$ 범위 때문에 단 한 번도 발동하지 않았습니다. 결과적으로 **서로 다른 82~147개의 질문을 던져도 매번 똑같은 단 1개의 힌트만 반환**하는 고장 상태에 빠졌습니다.
3. **부호 반전 역설 (Sign Inversion Paradox, `crow_core.py#L595`, `#L603-L614`)**:
   - 나쁜 패턴(`polarity < 0`)을 학습할 때 시냅스 행렬에는 $-k v^T$를 더했는데(회상 결과 $r \approx -v$), `value_bank.json`에는 부호 없는 $+v$와 `abs(polarity)`를 저장했습니다. 그 결과 회상 내적이 $(+v)\cdot(-v) \approx -1.0 < 0.35$가 되어 **부정적 기억/실패 패턴은 100% 회상 불가능**해졌고, 잘못된 기억을 `-1.5`로 교정하려 할수록 `importance`가 `+1.5`씩 오히려 증가하는 모순이 발생했습니다.
4. **중요도 래칫 죽음의 나선 (Importance Ratchet Death Spiral, `crow_core.py#L618-L624`, `#L688`)**:
   - 시간 감쇠 없는 누적 `importance`가 최대 `339.39`까지 치솟았고, 500개 슬롯의 최솟값조차 `1.6866`에 달해 **새로 들어오는 모든 기억(`|polarity| <= 1.5`)이 삽입된 바로 그 밀리초에 즉시 축출(evict)**되었습니다.
5. **기타 부가 결함**: 힌트 `[:200]` 자르기(87.8% 절단), 프로젝트 필터링 전 `top_k` 선행 슬라이싱, 런타임에 호출되지 않던 `build_faiss_index()` 등이 복합 작용했습니다.

### 2.3 운영 및 런타임 마찰: 왜 텍스트 서버리스로 급선회했는가?

설상가상으로 `torch` + `sentence-transformers` + `nomic-embed-text-v1.5` + `134 MiB crow.bin` 로딩은 **콜드스타트에만 3~4초 이상**이 소요되었고, `crow.bin.lock` PID 잠금 방식 때문에 여러 IDE/터미널 창에서 동시에 접근할 수 없었습니다.  
결국 `v1.5.0` 서버리스 전환 당시 **Python 기반 단명 CLI Hook(`hook session-start`, `hook pre-invocation`, `hook post-tool`)의 지연시간 제약(테스트 기준 콜드 엔진 `<40ms`, E2E CLI `<500ms`)을 맞추기 위해 임베딩과 뉴럴 행렬을 모두 포기하고 SQLite FTS5로 후퇴**한 것입니다.

> **결론**: Python과 PyTorch를 버리고 **Native C++20 단일 바이너리**로 전환하면, 레거시 임베딩 엔진을 마비시켰던 콜드스타트·잠금·의존성 마찰이 근본적으로 사라집니다. **우리는 이제 2023~2026년 최신 뇌 모방 뉴럴 메모리 연구를 C++20 SIMD 네이티브 성능 위에 그대로 구현할 수 있습니다.**

---

## 3. 5가지 뇌 모방 뉴럴 메모리 아키텍처 제안

아래 5가지 제안은 모두 **Zero-Python Native C++20 환경(단일 바이너리 + 내장 SQLite3)**에서 동작하며, 단순 키워드 검색기가 아닌 **실제 인간의 뇌 신경과학 메커니즘**에 뿌리를 두고 있습니다.

---

### 제안 1. Sparse Modern Hopfield + Oja/STDP 시냅스 연상 기억
*(부제: 정통 해마 CA3 어트랙터 모델의 수학적 완벽 진화형)*

#### 1) 핵심 개념 & 뇌 모방 메커니즘
인간의 뇌 해마 **CA3 영역**은 부분적인 단서(cue)만 주어져도 거대한 신경망의 에너지 지형(Energy Landscape)을 타고 내려가 원래의 온전한 기억 패턴으로 수렴하는 **자기연상 어트랙터 네트워크(Auto-associative Attractor Network)**입니다.

- **Sparse Modern Hopfield ($\alpha$-entmax / sparsemax)**:
  - Ramsauer et al. (ICLR 2021, `arXiv:2008.02217`)의 연속 현대 홉필드 네트워크는 지수적 저장 용량을 제공하지만, 기존 `softmax` 주의(attention) 가중치는 관련 없는 기억에도 0이 아닌 미세한 확률을 부여해 여러 기억이 뒤섞이는 **준안정 혼합 상태(Metastable Mixing)**를 일으킵니다.
  - 이를 해결한 **Sparse Modern Hopfield** (Hu et al., NeurIPS 2023 `arXiv:2309.12673`; Santos/Martins et al., ICML 2024 `arXiv:2402.13725`)는 $\alpha$-entmax($\alpha=1.5$ 또는 $2.0$ sparsemax) 변환을 통해 에너지 함수를 최소화합니다.
  - 수식: $E(\xi) = -\Psi_\alpha(\beta X^T \xi) + \frac{1}{2}\xi^T \xi$, 회상 업데이트: $\xi^{\text{new}} = X\,\alpha\text{-entmax}(\beta X^T \xi)$. 무관한 기억의 가중치를 **정확히 `0.0`**으로 절단하여 단일 기억 또는 소수 정예 기억으로 깨끗하게 수렴합니다.
- **온라인 평균 중심화 + Oja 정규화 + 비대칭 STDP**:
  - **온라인 중심화**: 레거시 Rank-1 붕괴를 원천 차단하기 위해 레지스터별 이동 평균 $\mu_k, \mu_v$를 빼고($\tilde{k} = \text{norm}(k - \mu_k)$) 연산합니다.
  - **Oja's Rule**: $\Delta w_i = \eta y(x_i - y w_i)$ 항을 통해 가중치 노름($\|w\|_2 \to 1$)을 자기 항상성(homeostasis)으로 자동 정규화하여 가중치 폭주와 망각을 방지합니다.
  - **STDP (Spike-Timing-Dependent Plasticity)**: 시간차 $\Delta t = t_{\text{post}} - t_{\text{pre}}$에 따라 **에러 발생($t_{\text{pre}}$) $\to$ 해결책 성공($t_{\text{post}}$)** 순서는 시냅스를 강화(LTP)하고 역순은 약화(LTD)시켜, 단순 유사도를 넘어 **인과 방향성**을 시냅스에 각인합니다.

#### 2) 아키텍처 동작 흐름
```mermaid
flowchart LR
    Q["질의 텍스트"] --> E["네이티브 감각 피질 (C++ mmap Model2Vec / GGUF)"]
    E --> C["중심화 & SIMD 정규화 (q - mu_k)"]
    C --> H["Sparse Hopfield 에너지 수렴<br/>(alpha-entmax, Exact Sparse Retrieval)"]
    H --> STDP["STDP 시냅스 전이<br/>(에러 -> 해결책 인과 홉)"]
    STDP --> P["부호 분리 스코어링<br/>(polarity_net 부호 & 반감기 감쇠)"]
```

#### 3) 기술적 영향 (Native C++20 기준)
- **CPU 지연시간 / 자원**: 10,000개 기억 × 256차원 `float32` 기준 행렬 크기 `10.2 MB`(`int8` 양자화 시 `2.5 MB`). C++20 AVX2/NEON SIMD 내적 + sparsemax 연산에 **0.5–2 ms**, 전체 RAM **10–25 MB**, 콜드스타트 **< 10 ms**.
- **의존성**: Python/PyTorch 제로. 표준 C++20 + 선택적 SIMD 내장함수(스칼라 폴백 포함).
- **실패 모드 및 완화책**:
  - *실패 모드*: $\beta$(역온도)가 너무 높으면 1개 기억에 과집중하고, 너무 낮으면 희소성이 사라짐.
  - *완화책*: $\alpha$-entmax($\alpha=1.5$) + 입력 임베딩 동적 분산에 비례한 적응형 $\beta$ 적용, 그리고 기존 `crow_core.py`의 부호 반전 버그를 막기 위해 **유사도 공간($k, v$)은 항상 양(+)의 의미 방향에 두고 `polarity_net`은 후단 가중치·stance(`use`/`avoid`)로 분리**.

#### 4) 유저 체감 영향 (UX)
- 과거 `crow_core.py`에서 꿈꿨던 **"질문을 던지면 찰떡같이 관련된 과거 경험을 연상해 내는 경험"**이 드디어 버그 없이 눈 깜짝할 사이(`< 10ms`)에 작동합니다.
- `"이 에러 전에 어떻게 고쳤지?"`라고 물으면, 에러 자체뿐만 아니라 STDP로 인과 연결된 **해결 커맨드/아키텍처 교훈**이 함께 떠오릅니다.
- 생성형 환각(Hallucination)이 0%이며, 항상 실제 저장된 경험의 희소 볼록 결합(sparse convex combination)으로 회상되므로 정확도가 높습니다.

#### 5) 유저 비전 부합도
- **매우 높음 (전통적 뇌 모방의 정석)**. 1982년 홉필드 네트워크와 헤비안/Oja/STDP 시냅스 가소성이라는 고전 계산신경과학의 정수를 2023~2024년 최신 Sparse Hopfield 수학으로 완벽히 현대화했습니다. 다만 순수 어트랙터 모델만으로는 **시간 경과에 따른 '일화 기억 → 일반 원칙' 수면 통합**이나 **불필요한 빌드 노이즈 필터링**은 별도 레이어가 필요합니다.

---

### 제안 2. Titans / MIRAS 테스트-타임 뉴럴 메모리
*(부제: 도파민 놀라움 게이트 & 실시간 가소성 C++20 마이크로-MLP 엔진)*

#### 1) 핵심 개념 & 뇌 모방 메커니즘
인간의 뇌는 모든 순간을 똑같이 기억하지 않습니다. 예측과 일치하는 뻔한 자극은 무시하고, **예측 오차(Prediction Error)가 큰 "놀라운(Surprising)" 사건에 도파민을 분비하여 시냅스를 즉각 재구성**합니다.

- **Google Research Titans (`arXiv:2501.00663`, 2025) & MIRAS (`arXiv:2504.13173`, 2025)**, 그리고 **TTT (`arXiv:2407.04620`) / Gated DeltaNet (`arXiv:2406.06484`)**:
  - 추론 시간(Test-Time) 자체를 학습 시간으로 취급하여, 신경망 파라미터 $M_t$ 자체를 메모리에 저장하고 매 경험마다 경사하강법(Gradient Descent)으로 가중치를 업데이트합니다.
  - **핵심 방정식 (Titans LMM)**:
    - **순간 놀라움 + 모멘텀(적격 흔적, Eligibility Trace)**:
      $$S_t = \eta_t S_{t-1} - \theta_t \nabla \ell(M_{t-1}; k_t, v_t)$$
    - **적응형 망각 게이트 (Active Forgetting)**:
      $$M_t = (1 - \alpha_t) M_{t-1} + S_t$$
  - 여기서 $\nabla \ell$이 크다는 것은 현재의 뇌($M_{t-1}$)가 이 상황을 전혀 예측하지 못했다는 **놀라움(Surprise)**을 뜻하며, 모멘텀 $S_t$는 그 놀라움의 여운을 이어받아 연속된 디버깅 맥락을 통째로 학습시킵니다. 반대로 매번 성공하는 일상적인 `ctest pass` 같은 기억은 $\nabla \ell \approx 0$이므로 뇌 가중치를 어지럽히지 않고 자연스럽게 걸러집니다.

#### 2) 아키텍처 동작 흐름
```mermaid
flowchart TB
    I["입력 경험 (k_t, v_t)"] --> MLP["초소형 2층 C++20 SIMD 마이크로-MLP (M_{t-1})<br/>256 -> 256 -> 256 (~131K params, ~1MB)"]
    MLP --> LOSS["예측 오차 / 놀라움 계산 (loss = ||M(k_t) - v_t||)"]
    LOSS -->|"놀라움 낮음 (뻔한 반복)"| SKIP["가중치 갱신 생략 / 중요도 최소 (노이즈 억제)"]
    LOSS -->|"놀라움 높음 (신규 버그/전환점)"| UPDATE["모멘텀 S_t & 망각 게이트 (1-alpha_t)로<br/>M_t 온라인 역전파 (0.2~1ms)"]
    UPDATE --> STORE["SQLite 에피소드 저장소 + 라우팅 단서 결합 (MAC)"]
```

#### 3) 기술적 영향 (Native C++20 기준)
- **CPU 지연시간 / 자원**: 256차원 2-layer 마이크로-MLP(~131K 파라미터)와 모멘텀 버퍼는 `float32` 기준 **약 1.05 MB BLOB**에 불과하며, C++20 SIMD 순전파 + 해석적 역전파(1 step)가 **0.2–1 ms** 내에 끝납니다. 전체 RAM **5–15 MB**.
- **의존성 및 콜드스타트**: `crow.db`의 `register_state` 테이블에서 1MB BLOB을 읽어오는 데 **< 2 ms**.
- **치명적 한계와 완화책 (필수 이해 사항)**:
  - *실패 모드 1 (정확한 리터럴 복원 불가)*: 분산된 신경망 가중치 $M_t$만으로는 `"--strict-project"` 같은 정확한 CLI 플래그, 파일 경로, 정규식, 에러 코드를 100% 환각 없이 디코딩할 수 없습니다.
  - *실패 모드 2 (파국적 망각, Catastrophic Forgetting)*: 세션 성격이 급변할 때 최근 기울기가 과거 지식을 덮어쓸 수 있습니다.
  - *완화책*: Titans 논문의 **MAC (Memory as a Context)** 패턴을 응용해, 마이크로-MLP $M_t$는 **(1) 놀라움/중요도 게이트(Salience Gate)**와 **(2) 잠재 연상 단서 생성기(Latent Cue Router)**로만 사용하고, 실제 텍스트 인출은 무손실 SQLite 에피소드 저장소와 결합해야 합니다. 또한 손실 함수로 MIRAS *Yaad*의 **Huber Loss**를 사용해 극단적 이상치(noise spike)로부터 가중치를 보호합니다.

#### 4) 유저 체감 영향 (UX)
- AI 코딩 에이전트가 매번 `PostToolUse` 훅으로 수십 번씩 반복적인 빌드 로그를 쏟아내도, **"이미 아는 패턴"은 놀라움 점수가 낮아 기억 은행을 오염시키지 않습니다.**
- 반대로 평소 잘 통과하던 테스트가 갑자기 생소한 에러로 터지거나 사용자가 아키텍처 방향을 급선회하면, 놀라움 게이트가 즉각 반응해 **높은 시냅스 우선순위와 모멘텀 맥락**을 부여합니다.

#### 5) 유저 비전 부합도
- **높음 (현대 딥러닝 신경과학의 최전선)**. 시냅스 자체가 추론 중에 스스로 학습한다는 점에서 매우 "뇌"답습니다. 단, **단독 메모리로 쓰면 정확한 코드/문자열 회상에 취약**하므로 반드시 무손실 에피소드 저장소와 짝을 이루어야 실전에서 잘 작동합니다.

---

### 제안 3. CLS 이중기억 시스템 — 해마-신피질 + 수면 통합
*(부제: HippoRAG 2 / Larimar 기반 "각성-수면" 이중 학습 메모리)*

#### 1) 핵심 개념 & 뇌 모방 메커니즘
심리학·신경과학의 **보완 학습 시스템 이론(Complementary Learning Systems, CLS — McClelland, McNaughton & O'Reilly)**에 따르면, 인간이 기존 지식을 망각하지 않으면서도 방금 겪은 사건을 즉각 기억할 수 있는 이유는 뇌에 속도와 역할이 다른 **두 개의 기억 장치**가 공존하기 때문입니다.

1. **해마 (Hippocampus — 빠른 일화 기억, Fast Episodic)**: 하루 동안 겪은 개별 사건("어제 `CMakeLists.txt`에서 `-DSQLITE_ENABLE_FTS5` 빼먹어 링크 에러 남")을 **원샷(one-shot)으로 간섭 없이** 빠르게 인덱싱합니다(치아이랑 DG의 희소 패턴 분리 + CA3 연상).
2. **신피질 (Neocortex — 느린 의미 기억, Slow Semantic)**: 밤에 잠을 자는 동안(Offline Sleep Replay) 해마가 재생(replay)해 주는 여러 일화들을 통합하여 **"C++ SQLite 내장 빌드 시 반드시 FTS5와 THREADSAFE 플래그를 켜야 한다"는 일반화된 원칙(Schema)**을 추출하고, 불필요한 잡기억의 시냅스는 가지치기(Synaptic Pruning)합니다.

- **최신 논문 근거**:
  - **HippoRAG** (NeurIPS 2024, `arXiv:2405.14831`) & **HippoRAG 2** (ICML 2025, `arXiv:2502.14802`): 해마형 엔티티-에피소드 비스키마 그래프 위에서 **개인화 페이지랭크(Personalized PageRank, PPR: $\pi = (1-\gamma)s + \gamma P^T \pi$)**를 실행해 다중 홉 연상을 구현했습니다. 특히 HippoRAG 2는 초기 GraphRAG가 단순 사실 검색에서 약해지는 문제를 "원문 에피소드 노드를 그래프에 함께 포함"시켜 해결했습니다.
  - **Larimar** (ICML 2024, `arXiv:2403.11901`): 해마의 일화 행렬에 원샷 쓰기 및 선택적 망각(4–10× 빠른 편집)을 수학적으로 구현했습니다.

#### 2) 아키텍처 동작 흐름
```mermaid
flowchart LR
    subgraph Awake["각성 모드 (실시간 C++ CLI Hook, zero-LLM)"]
        A1["에피소드 인코딩<br/>(mmap Model2Vec + 경량 키워드/엔티티)"] --> A2["해마 인덱스 저장<br/>(SQLite 에피소드 + 희소 CSR 그래프)"]
        Q["질의"] --> PPR["HippoRAG 2 스타일 C++ 희소 PPR<br/>(1~8ms CPU 다중 홉 탐색)"]
        A2 --> PPR
    end
    subgraph Sleep["수면 모드 (세션 종료 / 유휴 / crow admin evolve)"]
        S1["유사 일화 클러스터링 & 리플레이"] --> S2["신피질 원칙(arch/style) 승격<br/>& 중복 에피소드 압축"]
        S2 --> S3["약한 시냅스 가지치기 (Pruning)<br/>& Larimar식 선택적 망각"]
    end
    A2 -.->|"세션 종료 / 백그라운드"| S1
    S2 -.->|"Tier-1 Core Principles 갱신"| PPR
```

#### 3) 기술적 영향 (Native C++20 기준)
- **CPU 지연시간 / 자원**: 1만~5만 개 노드 규모의 희소 그래프 위에서 10~15회 반복하는 C++20 CSR Power Iteration PPR은 **1–8 ms**, RAM **15–45 MB**.
- **의존성 및 주의점 (중요 병목!)**:
  - *실패 모드 1 (핫 패스 LLM 지연)*: 원 논문 HippoRAG는 `ingest` 시 LLM으로 OpenIE 트리플을 추출합니다. 이를 CLI `PreToolUse`/`PostToolUse` 훅에서 호출하면 수 초가 걸려 타임아웃 납니다.
  - *완화책*: **엄격한 각성(Awake) vs 수면(Sleep) 분리**. 각성 상태(CLI Hook)에서는 외부 LLM을 **절대** 호출하지 않고 순수 C++ 로컬 엔티티/임베딩 정규식+청킹으로 `<5ms` 내 기록하며, 추상화/요약은 세션 종료 후 "수면 통합" 단계에서만 통계 클러스터링(또는 선택적 비동기 호출)으로 실행합니다.
  - *실패 모드 2 (허브 헤어볼)*: `"cpp"`, `"git"` 같은 고차수 노드가 PPR 점수를 독식함 $\to$ 역차수 가중치(Inverse-Degree Dampening)로 해결.

#### 4) 유저 체감 영향 (UX)
- 초기에는 자잘한 일화들이 쌓이다가도, 작업 세션이 거듭되고 수면 통합이 돌면 **`[Core Principles]`(Tier 1)가 점점 프로젝트의 본질적인 아키텍처 철학으로 숙성**됩니다.
- 단일 키워드 매칭이 아닌 `"A 모듈의 변경 → B 테스트 깨짐 → C 설정 수정"` 같은 **다중 홉 맥락 연결**이 자연스럽게 살아납니다.
- 원문 에피소드가 그래프에 보존되므로(HippoRAG 2), AI가 근거 없는 말을 지어내지 않고 정확한 출처를 인출합니다.

#### 5) 유저 비전 부합도
- **매우 높음 (인지과학적 구조 완성도 최상)**. "단순 메모장"과 "진정한 기억 체계"의 가장 큰 차이인 **기억의 숙성(Consolidation)과 망각(Pruning)**을 아키텍처 수준에서 구현합니다. 다만 실시간 CLI 훅 회상 속도만 놓고 보면 PPR보다 2-hop 확산 활성화(제안 5)가 구현이 더 간결하고 예측 가능합니다.

---

### 제안 4. Kanerva SDM + HDC/VSA 초차원 분산 기억
*(부제: 소뇌/대뇌피질 10,000차원 벡터 기호 아키텍처)*

#### 1) 핵심 개념 & 뇌 모방 메커니즘
생물학적 뇌는 정보를 컴퓨터처럼 특정 주소번지(포인터)에 저장하지 않고, **수만 개의 뉴런에 동시에 걸친 분산 활성 패턴(Distributed Holographic Representation)**으로 저장합니다. 소뇌의 과립세포(Granule cells) 구조를 수학화한 Pentti Kanerva의 **희소 분산 기억(Sparse Distributed Memory, SDM)**과 **초차원 컴퓨팅 / 벡터 기호 아키텍처(HDC/VSA)**가 이 원리를 구현합니다.

- **학술적 근거**:
  - Bricken & Pehlevan (NeurIPS 2021)은 **현대 Transformer의 Attention 메커니즘이 수학적으로 Kanerva SDM과 동치(approximation)**임을 증명했습니다.
  - Kleyko et al. (*ACM Computing Surveys*, 2022–2023) 및 TorchHD (*JMLR* 2023)는 $D \in [4096, 10000]$ 차원의 이진/양극 초벡터(Hypervector) 대수를 정립했습니다.
- **3대 신경 대수 연산 (C++20 `std::popcount` / AVX2 네이티브 최적화)**:
  1. **결합 (Binding, $\otimes$)**: 원소별 XOR. 서로 다른 개념을 묶어 새로운 개념을 만듭니다 (`역할 ⊗ 값`, 예: `HV(register:bug) ⊗ HV(project:crow) ⊗ HV(content)`). 역연산이 가능해 나중에 대수적으로 다시 분리(Unbinding)할 수 있습니다.
  2. **묶음 (Bundling, $\oplus$)**: 원소별 다수결/합산. 여러 기억을 하나의 중첩(Superposition) 상태로 포개어 저장합니다.
  3. **치환 (Permutation, $\rho$)**: 순환 비트 시프트(bit-shift)로 시간 순서나 시퀀스 인과를 인코딩합니다.

#### 2) 아키텍처 동작 흐름
```mermaid
flowchart LR
    T["텍스트 + 메타데이터<br/>(project, register, polarity)"] --> E["경량 임베딩 (mmap Model2Vec)<br/>또는 UTF-8 N-gram"]
    E --> LSH["SimHash (LSH) 투영<br/>D = 8192~10000 bit 이진 초벡터"]
    LSH --> BIND["VSA 대수적 결합 (XOR)<br/>HV_mem = HV_reg XOR HV_proj XOR HV_content"]
    BIND --> POP["C++20 uint64_t 배열 + std::popcount / AVX2<br/>(< 0.2ms CPU 해밍 거리 회상)"]
```

#### 3) 기술적 영향 (Native C++20 기준)
- **CPU 지연시간 / 자원**: $D=10,000$비트 이진 초벡터 1개는 단 **1.25 KB** (`uint64_t` 157개). C++20 `std::popcount`와 AVX2 명령어로 기억 10,000개를 전수 스캔해도 **0.2 ms 미만(`< 0.2 ms`)**입니다. 전체 RAM **10–15 MB**, 콜드스타트 **< 5 ms**.
- **의존성**: 외부 라이브러리 0개. 순수 C++20 `<bit>` 표준 헤더만으로 동작합니다.
- **실패 모드 및 완화책**:
  - *실패 모드 1 (의미적 동의어 맹점)*: 순수 랜덤 N-gram 기반 HDC는 `"OOM"`과 `"메모리 부족"`의 해밍 거리가 직교(50%)가 되어 의미 연상을 못 합니다.
  - *완화책*: 감각 피질에서 `mmap` Model2Vec 등 정적 밀집 임베딩을 먼저 추출한 뒤 **SimHash(무작위 초평면 부호 투영)**로 이진 초벡터로 변환하면 **의미 유사도(코사인 각도)가 해밍 거리로 그대로 보존**되면서도 VSA의 대수적 결합(`register ⊗ project ⊗ polarity`)과 `<0.2ms` 비트 연산 이점을 모두 얻을 수 있습니다.
  - *실패 모드 2 (중첩 간섭, Crosstalk)*: 한 번들($\oplus$)에 약 $0.05D \sim 0.15D$개 이상의 벡터를 포개면 잡음이 급증함 $\to$ Kanerva Hard Locations + Clean-up Memory(SQLite 원본 대조)로 완화.

#### 4) 유저 체감 영향 (UX)
- **극한의 반응 속도**: 매 턴 프롬프트 제출 시 유저가 어떠한 지연도 물리적으로 인지할 수 없는 수준(`< 0.2ms` 회상)으로 동작합니다.
- `"이 프로젝트에서 + bug 레지스터 + 부정적 경험"` 같은 복합 구조 질의를 대수적 Unbinding 한 번으로 초고속 필터링 및 연상합니다.

#### 5) 유저 비전 부합도
- **중상 (컴퓨팅 효율과 소뇌 분산 표상의 절묘한 결합)**. 홀로그래픽 분산 표현이라는 뇌의 수학적 본질에 충실하지만, **단독으로는 시간적 인과(에러 $\to$ 수정)의 다중 홉 탐색이나 수면 중 개념 추상화 같은 동적 인지 과정을 표현하기에는 정적**입니다.

---

### 제안 5. SYNAPSE 뉴럴 시냅스 그래프 — 확산 활성화 + LIF/CfC 연속시간 역학
*(부제: 측억제·팬 효과·불규칙 시간 역학을 결합한 차세대 뇌 모방 하이브리드 코어)*

#### 1) 핵심 개념 & 뇌 모방 메커니즘
단순한 벡터 검색이나 일반 Knowledge Graph RAG는 **"문맥 터널링(Contextual Tunneling)"**에 빠집니다. 즉, 첫 질의와 표면적으로 비슷한 단어 몇 개만 좁게 파고들다가 정작 뇌 속의 연관 신경망으로 넓고 깊게 퍼져나가는 연상 작용을 놓칩니다. **SYNAPSE (Jiang et al., ACL 2026 Findings, `arXiv:2601.02744`)**와 **CfC (Closed-form Continuous-time Neural Networks, Hasani et al., *Nature Machine Intelligence*, 2022)**는 이를 생물학적 뉴런 역학으로 정면 해결합니다.

1. **확산 활성화 (Spreading Activation, Collins & Loftus + ACT-R)**:
   - 질의가 들어오면 이중 앵커(의미 벡터 + 정확한 코드 심볼 BM25)가 초기 뉴런(기억 노드)들을 발화(fire)시키고, 이 전기적 활성 에너지 $A_i(t)$가 2~3홉에 걸쳐 시냅스 엣지 $W_{ij}$를 타고 인접 기억으로 흘러갑니다.
2. **팬 효과 (Fan Effect, 차수 희석)**:
   - 인간 기억 실험에서 한 개념에 너무 많은 기억이 매달려 있을수록 인출 에너지가 분산되어 느려지고 약해집니다. 그래프에서 `"cpp"`나 `"error"` 같은 거대 허브 노드가 모든 점수를 싹쓸이하지 않도록 차수($\deg(u)$)의 제곱근/로그로 전파 에너지를 희석시킵니다.
3. **측억제 (Lateral Inhibition, $k$-WTA & LIF 막전위)**:
   - 생물학적 신경망에서는 강하게 발화한 뉴런이 주변의 애매한 뉴런들을 억제하여 선명한 승자만 남깁니다(Winner-Take-All). 각 홉에서 임계 막전위(LIF Threshold)를 넘지 못한 약한 신호는 누설(Leaky decay)로 소멸시키고 상위 $k$개 활성 경로만 생존시켜 잡음을 차단합니다.
4. **불규칙 시간 간격 연속 역학 (CfC / ACT-R 멱법칙 감쇠)**:
   - 개발자의 작업 시간 간격 $\Delta t$는 극도로 불규칙합니다(쉘 명령 사이는 2초, 다음 세션까지는 14일). 일반 RNN/고정 감쇠 $\lambda$는 이 불규칙성을 다루지 못하지만, **CfC의 닫힌 형식(Closed-form) 미분방정식 해**는 ODE 솔버 없이도 임의의 $\Delta t$에 대해 뉴런의 시냅스 전도도와 기억 가용성(Availability)을 0.1밀리초 미만으로 연속 감쇠시킵니다.

#### 2) 아키텍처 동작 흐름
```mermaid
flowchart TB
    Q["질의"] --> A["이중 감각 앵커링<br/>(Dense Vector + FTS5 BM25 심볼)"]
    A --> S0["초기 발화 뉴런 집합 (Anchor Nodes)"]
    S0 -->|"Hop 1: Oja/STDP 시냅스 전파<br/>+ Fan Effect 차수 희석"| S1["1차 연상 뉴런<br/>(LIF 막전위 누설 & k-WTA 측억제)"]
    S1 -->|"Hop 2: 인과/시간/공동활성 엣지"| S2["2차 인과 뉴런<br/>(예: 에러 -> 과거 해결책 -> 아키텍처 원칙)"]
    S2 --> DECAY["CfC / ACT-R 연속시간 가용성 보정<br/>(불규칙 delta_t 반영, <0.1ms)"]
    DECAY --> OUT["최종 활성화된 기억 + 활성화 경로(설명 가능성)"]
```

#### 3) 기술적 영향 (Native C++20 기준)
- **CPU 지연시간 / 자원**: 1만 개 노드 / 10만 개 시냅스 엣지 기준 C++20 2~3홉 희소 그래프 순회(CSR/인접 리스트)는 **0.5–3 ms**, RAM **15–35 MB**. 64-뉴런 CfC 셀은 C++20에서 **< 0.1 ms**.
- **의존성 및 콜드스타트**: 순수 C++20 + 내장 SQLite WAL 내부 `synapses` 엣지 테이블만으로 구동(`mmap` Model2Vec 결합 시 총 CLI 콜드스타트 **< 10 ms**).
- **실패 모드 및 완화책**:
  - *실패 모드 1 (그래프 폭주/스노우볼)*: 엣지가 많아지면 3~4홉 이후 관련 없는 기억까지 다 켜짐 $\to$ **Fan Effect + k-WTA 측억제 + 최대 2~3홉 제한**으로 완벽 차단.
  - *실패 모드 2 (초기 Cold-Start 시 엣지 부족)*: 막 설치한 시점에는 시냅스 엣지가 0개 $\to$ 초기 0개일 때는 1차 Dense + Sparse Hopfield + BM25 앵커가 단독으로 즉시 동작하고, 사용하면서 공동 회상(`_track_hit`)과 세션 인접성(`ingest` STDP)이 자동으로 엣지를 배선함(Hebbian *"Neurons that fire together, wire together"*).

#### 4) 유저 체감 영향 (UX)
- **"어떻게 그 기억을 떠올렸는지"가 인간의 사고 흐름 그대로 설명 가능**합니다. 예: *"질문(WAL 락 오류) $\to$ 유사 과거 에러(SQLITE_BUSY) $\to$ STDP 인과 해결책(트랜잭션 분리 패턴)"* 처럼 연쇄적 통찰을 제공합니다.
- 어제 방금 겪은 맥락(단기 활성)과 3개월 전 겪었지만 여러 번 반복 인출된 핵심 뼈대(장기 강화 LTP + 멱법칙 감쇠)가 인간 기억 곡선처럼 자연스럽게 균형을 이룹니다.

#### 5) 유저 비전 부합도
- **최상 (5개 제안 중 1위)**. 뇌의 시냅스 연결, 발화 임계치(LIF), 측억제(Lateral Inhibition), 팬 효과(Fan Effect), 시간 연속성(CfC)을 가장 충실하게 소프트웨어 엔지니어링에 이식한 구조이며, 무엇보다 **메모장식 단발 조회가 아니라 "연상 네트워크"로 동작한다**는 점에서 유저의 요구사항과 정확히 일치합니다.

---

## 4. 5가지 제안 종합 비교 & Zero-Python 네이티브 감각 피질 현실 검증

### 4.1 5대 뇌 모방 아키텍처 종합 비교 매트릭스 (Native C++20 기준)

| 비교 항목 | 제안 1: Sparse Hopfield + Oja/STDP | 제안 2: Titans / MIRAS Test-Time | 제안 3: CLS (HippoRAG 2 / Larimar) | 제안 4: Kanerva SDM + HDC/VSA | 제안 5: SYNAPSE + LIF/CfC 그래프 |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **뇌 모방 핵심 원리** | 해마 CA3 어트랙터 & STDP | 도파민 놀라움 & 온라인 가소성 | 해마(일화) + 신피질(수면 통합) | 소뇌/피질 10k차원 홀로그래픽 분산 | 확산 활성화, 측억제, 팬 효과, CfC |
| **C++ CPU 회상 (1만 건)** | **0.5–2 ms** | **0.2–1 ms** | 1–8 ms | **< 0.2 ms** (최고속) | **0.5–3 ms** |
| **메모리(RAM) 점유** | 10–25 MB | 5–15 MB | 15–45 MB | 10–15 MB | 15–35 MB |
| **단명 CLI Hook 적합성** | **최상** | **최상** (C++ 마이크로-MLP) | 상 (조회는 빠름, 쓰기 분리 필요) | **최상** | **최상** |
| **다중 홉 연상 능력** | 중 (STDP 1홉 전이) | 하 (단독으로는 라우팅 위주) | **최상** (PPR 다중 홉) | 하 (조합 필터링 특화) | **최상** (제어된 2~3홉 확산) |
| **생성형 환각 위험** | **없음 (0%)** | 높음 (단독 디코딩 시; MAC로 완화) | **없음 (0%)** | **없음 (0%)** | **없음 (0%)** |
| **노이즈(반복 빌드) 내성** | 중 | **최상** (Surprise Gate) | 상 (수면 가지치기) | 중 | 상 (k-WTA 측억제) |
| **구현·유지보수 난이도** | 중 | 중상 | 상 (수면 파이프라인 필요) | 중하 | 중 |
| **유저 비전 부합도** | ★★★★☆ | ★★★☆☆ (보조 게이트로 최적) | ★★★★☆ | ★★★☆☆ | **★★★★★** |

### 4.2 Zero-Python 네이티브 감각 피질(인코더) 현실 비교표

어떤 뇌 모방 모델을 쓰든 텍스트를 신경 표상으로 바꾸는 **감각 피질(Encoder)**이 필요합니다. Python을 배제한 C++20 환경에서 선택할 수 있는 현실적인 스택 비교는 다음과 같습니다.

| C++ 네이티브 인코더 스택 | 콜드스타트 지연 | 단건 CPU 추론 | RAM 점유 | 배포 크기 | Crow Memory 적합 역할 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Pure C++20 `mmap` Model2Vec** (증류 정적 임베딩 테이블 바이너리 직접 매핑) | **< 5 ms** (OS 페이지 캐시 `mmap`) | **< 0.2 ms** (SIMD 행 합산) | 30–80 MB | ~15–30 MB (단일 `.cmvec` 파일) | **단명 CLI Hook 최적** (외부 DL 런타임 0개, 순수 C++20) |
| **Native `llama.cpp` (GGUF Q8_0/Q4_K) 또는 ONNX Runtime C/C++ API** (`bge-small`/`multilingual-e5`) | 150–400 ms | 2–8 ms | 150–350 MB | ~40–120 MB | **상주형 `crow serve-stdio` MCP 최적** (한↔영 교차언어 정밀도 최상) |
| **Python / PyTorch (`sentence-transformers`)** | **3.0–4.0 s+** | 15–50 ms+ | 1.5–2.5 GB+ | 1.5–3+ GB | **완전 퇴출 (Disqualified)** |

> **핵심 통찰 — Dual-Speed(이중 속도) C++ 네이티브 감각 피질 전략**:  
> - **단명 CLI Hook (`crow hook ...`)**: `mmap` 기반 Pure C++20 Model2Vec 테이블(외부 런타임 불필요)로 **총 프로세스 실행 시간 `< 10~20 ms`**를 달성합니다.  
> - **상주형 MCP 서버 (`crow serve-stdio`)**: 호스트 에디터가 세션 내내 프로세스를 유지하므로 선택적 `llama.cpp` / ONNX C++ 백엔드를 시작 시 1회만 로딩하여 고품질 한↔영 다국어 임베딩을 제공합니다.  
> - **외부 모델 파일 미존재 환경 폴백**: 모델 파일이 아직 없거나 손상된 경우에도 FTS5 + N-gram 해시 투영으로 자동 폴백하여 **절대 크래시하지 않습니다(Fail-Open)**.

---

## 5. 최종 권장안: `Crow Brain v2` — Native C++20 3계층 뇌 모방 하이브리드 아키텍처

5가지 제안을 개별적으로 비교한 결과, **제안 5(SYNAPSE 확산 그래프 + LIF/CfC)를 중심 두뇌로 삼고, 제안 1·2·3의 검증된 뇌 기능을 각 계층의 적재적소에 배치하여 단일 C++20 바이너리(`crow` / `crow.exe`)로 컴파일하는 3계층 하이브리드(`Crow Brain v2`)**가 **"가장 뇌답고 + 가장 빠르며 + 가장 잘 작동하는"** 압도적 최적해입니다.

### 5.1 왜 이 조합이 최강인가?

1. **Zero-Python 단일 바이너리(`crow` / `crow.exe`)**: Python 설치, `pip`, `venv`, `python -S -E` 심 충돌을 **원천 제거**합니다. 설치(`crow install`), 훅(`crow hook`), 회상(`crow recall`), MCP 서버(`crow serve-stdio`)가 모두 하나의 네이티브 실행 파일에서 동작합니다.
2. **제안 5 (해마-대뇌 연상 그래프)가 뇌의 구조를 담당**: 기억을 고립된 메모지 조각이 아니라, 의미·인과·공동발화로 엮인 살아있는 신경망으로 유지하며 **다중 홉 연상 + Fan Effect + k-WTA 측억제**로 정확한 기억만 걸러냅니다.
3. **제안 1 (Sparse Modern Hopfield + Oja/STDP)이 연상의 수학과 인과 방향을 담당**: 레거시 `crow_core.py`가 실패했던 부분(FP16 언더플로우, Rank-1 붕괴, 부호 반전)을 $\alpha$-entmax 에너지 수렴 + 온라인 평균 중심화 + Oja 정규화 + STDP(`에러 → 해결책`)로 완벽히 수리합니다.
4. **제안 2 (Titans Surprise Gate)가 입구 문지기를 담당**: `PostToolUse` 훅에서 의미 없이 반복되는 빌드 성공 로그가 기억 은행을 덮어쓰지 못하도록 **C++ SIMD 마이크로-MLP 예측 오차(놀라움) 게이트**가 잡음을 걸러내고 정말 낯설고 중요한 사건에만 시냅스 강도를 높입니다.
5. **제안 3 (CLS Awake/Sleep)이 시간 경과에 따른 성장을 담당**: 낮(Awake)에는 무지연으로 기록·회상하고, 밤(Sleep / `crow admin evolve`)에는 반복된 에피소드들을 신피질 원칙(`arch`, `style`)으로 승격시키며 CfC/ACT-R 연속시간 역학으로 낡은 시냅스를 정리합니다.

### 5.2 `Crow Brain v2` Native C++20 전체 아키텍처 다이어그램

```mermaid
flowchart TB
    subgraph BIN["단일 Native C++20 바이너리: crow / crow.exe (Zero-Python)"]
        direction TB
        subgraph L1["Layer 1: 네이티브 감각 피질 (Dual-Speed Sensory Cortex)"]
            direction LR
            CLI["단명 CLI Hook<br/>(Pure C++20 mmap Model2Vec, <5ms 콜드스타트)"]
            MCP["상주 MCP Stdio (crow serve-stdio)<br/>(선택적 llama.cpp / ONNX C++ API, 2~8ms)"]
            LEX["내장 SQLite FTS5 BM25<br/>(정확한 심볼 / 에러코드 어휘 앵커)"]
        end

        subgraph L3_IN["Layer 3a: 전전두엽 놀라움 게이트 (Titans Surprise Gate)"]
            SG["C++20 SIMD 마이크로-MLP (256->256->256, ~1MB BLOB)<br/>모멘텀 S_t + Huber 손실로 놀라움(Salience) 판정"]
        end

        subgraph L2["Layer 2: 해마 연상 & 확산 코어 (Sparse Hopfield + SYNAPSE)"]
            direction TB
            DB[("내장 SQLite3 WAL: crow.db<br/>memories(key_vec, val_vec, surprise)<br/>synapses(src->dst, weight, edge_type)<br/>register_state(mu_k, mu_v, mlp_blob)")]
            HOP["1단계: 중심화 + Sparse Modern Hopfield<br/>(alpha-entmax 앵커 발화, <2ms SIMD)"]
            SPR["2단계: SYNAPSE 2-Hop LIF 확산 활성화<br/>(Oja/STDP 엣지 + Fan Effect + k-WTA 측억제)"]
            POL["3단계: 부호 분리 스코어링<br/>(CfC/ACT-R 연속 감쇠 × polarity_net 부호)"]
            DB --> HOP --> SPR --> POL
        end

        subgraph L3_SLEEP["Layer 3b: 수면 통합 (CLS Sleep Consolidation)"]
            SL["세션 종료 / crow admin evolve 시 실행<br/>• 공동 발화 엣지 강화 (LTP) 및 약한 엣지 가지치기<br/>• 반복 일화 -> Tier-1 신피질 원칙(arch/style) 승격<br/>• 온라인 중심(mu_k, mu_v) 및 스펙트럼 항상성 재조정"]
        end

        INST["내장 인스톨러 (crow install --tools ...)<br/>8대 IDE 어댑터에 crow.exe / crow 직접 등록"]
    end

    CLI --> HOP
    MCP --> HOP
    LEX --> HOP
    CLI -->|"ingest 시"| SG
    MCP -->|"ingest 시"| SG
    SG -->|"놀라움 반영 중요도 & STDP 엣지"| DB
    POL -->|"회상 Hit 피드백 (LTP)"| DB
    DB -.->|"Awake -> Sleep"| SL -.->|"통합 원칙 & 가지치기"| DB
```

---

## 6. AI 코딩 에이전트를 위한 C++20 구현 핸드오프 명세서 (Implementation Handoff Spec)

> **안내**: 이 섹션은 다른 AI 코딩 에이전트(Claude Code, Kimi Code, Cursor, Antigravity 등)가 본 보고서만 읽고도 `D:\OneDrive\Projects\Crow Memory` 리포지토리에서 **Python 없는 100% Native C++20 기반 `Crow Brain v2` (`v1.5.0`)**를 구현·검증·문서화할 수 있도록 설계된 **정밀 구현 계약서**입니다.

### 6.1 메타데이터 및 절대 깨뜨리면 안 되는 불변 계약 (MUST NOT BREAK)

1. **버전 및 GitHub 식별자 고정**:
   - **프로젝트 버전**: 모든 코드(`CROW_VERSION`), CMake, CLI `--version`, MCP `serverInfo.version`, 문서에서 반드시 **`1.5.0`** (`v1.5.0`)으로 고정합니다.
   - **GitHub ID / URL**: **`myk1yt`** (`https://github.com/myk1yt/crowmemory`).
2. **CLI & Hook 공개 인터페이스 100% 호환**:
   - 동일한 서브커맨드와 플래그를 유지합니다:
     - `crow hook session-start|pre-invocation|post-tool --format agy|claude|kimi|cursor|text`
     - `crow recall --query STR [--register R] [--domain D] [--top-k N] [--format hint|bias_block] [--project P] [--strict-project] [--no-stats]`
     - `crow ingest --key K --value V --register R [--polarity F] [--exit-code N] [--user-edited] [--project P]`
     - `crow admin --action diagnostics|drift|prompt|backup|evolve|project_info|delete|purge [--args JSON]`
     - `crow migrate [--dry-run|--apply]` / `crow serve-stdio` / `crow install --tools ...`
   - Hook Fail-Open 규약: DB 락·모델 누락·입력 오류 시에도 **항상 exit code `0`**으로 종료하고 빈 출력(또는 `agy`/`claude` `post-tool`의 `{}`)을 stdout으로 반환하며 진단은 stderr로만 출력합니다.
   - Hook 중복 방지 상태 파일(`.last_inject.json`, `.last_ingest.json`) 포맷과 동작을 유지합니다.
3. **MCP Stdio JSON-RPC 2.0 계약 (`2025-03-26`)**:
   - `crow serve-stdio`는 정확히 3개 툴(`crow_recall`, `crow_ingest`, `crow_admin`)과 2개 프롬프트(`crow_memory_bias`, `crow_evolved_rules`)를 노출합니다.
   - `crow_recall` 반환 필드(`register`, `key`, `value`, `similarity`, `confidence`, `project`, `stance`, `entry_uid`) 및 `crow_ingest` 반환(`{"status": "ingested"|"merged"|"rejected", ...}`)을 그대로 유지합니다.
4. **인지 모델 & 보안 불변량**:
   - 8개 레지스터(`style`, `bug`, `arch`, `context`, `life_pref`, `life_avoid`, `life_phil`, `life_context`), 부호 있는 `polarity_net` (`stance: "use" | "avoid"`), 비대칭 반감기(7일/60일/180일), `MAX_BANK = 500`, `MIN_PER_REGISTER = 15`, `CROW_ADMIN_TOKEN` 상수시간(`constant-time`) 검증 게이트, 프롬프트 인젝션 방어(`scrub_text`), `backup recover` 경로 제한을 유지합니다.
5. **기존 `crow.db` SQLite 100% 하위 호환**:
   - 기존 Python `v1.5.0` 사용자가 생성해 둔 `~/.crow-memory/crow.db` 파일을 그대로 열어 읽고, 기존 `memories`, `memories_fts`, `entry_evolve_hits` 테이블을 보존한 채 비파괴적 `ALTER TABLE` / `CREATE TABLE IF NOT EXISTS`로 업그레이드해야 합니다.
6. **지연시간 예산 & 오프라인 결정론적 테스트**:
   - 486개 이상 행 기준: 웜 회상 `< 5 ms`, 콜드 CLI 실행 `< 25 ms` (기존 Python ~180ms 대비 7배 이상 개선 목표).
   - 모든 CTest 단위/통합 테스트는 네트워크 호출 없이 오프라인에서 100% 결정론적으로 통과해야 합니다.

### 6.2 권장 C++20 프로젝트 구조 & 모듈 경계

Python `core/` 및 `scripts/install_plugin.py`의 역할을 아래 C++20 모듈 구조로 완전히 대체(또는 마이그레이션)합니다.

```text
Crow Memory/
├── CMakeLists.txt                   # C++20 (MSVC/Clang/GCC), SQLITE_ENABLE_FTS5, 선택적 llama.cpp/ONNX
├── third_party/
│   ├── sqlite3.c / sqlite3.h        # SQLite3 Amalgamation (FTS5 + WAL 내장, 외부 DLL 불필요)
│   └── nlohmann/json.hpp            # Header-only JSON 파서/직렬화
├── src/
│   ├── main.cpp                     # CLI 디스패처 (hook, recall, ingest, admin, serve-stdio, install, migrate)
│   ├── db/
│   │   ├── crow_db.hpp / .cpp       # SQLite3 WAL 래퍼, 스키마 마이그레이션, 백업/복구, CRUD, bias_block
│   │   └── crow_security.hpp / .cpp # CROW_ADMIN_TOKEN 상수시간 검증, 경로 제한, 프롬프트 인젝션 스크러버
│   ├── text/
│   │   └── crow_text.hpp / .cpp     # UTF-8 토크나이저, 한글/CJK 바이그램, FTS5 쿼리 이스케이프
│   ├── brain/
│   │   ├── crow_encoder.hpp / .cpp  # Dual-Speed 감각 피질 (mmap Model2Vec + 선택적 llama.cpp/ONNX + 오프라인 해시 폴백)
│   │   ├── crow_simd.hpp / .cpp     # AVX2 / ARM NEON / 표준 C++20 스칼라 폴백 벡터 연산
│   │   ├── crow_brain.hpp / .cpp    # 중심화(mu_k, mu_v), Sparse Hopfield(alpha-entmax), SYNAPSE 2-Hop LIF(Fan Effect/k-WTA/CfC), Oja/STDP, Titans 마이크로-MLP
│   │   └── crow_sleep.hpp / .cpp    # CLS 수면 통합 (에피소드 클러스터링, Tier-1 승격, 약한 시냅스 가지치기)
│   ├── cli/
│   │   └── hooks.hpp / .cpp         # session-start, pre-invocation, post-tool, .last_inject/.last_ingest 중복 제거
│   ├── mcp/
│   │   └── mcp_stdio.hpp / .cpp     # JSON-RPC 2.0 Stdio MCP 서버 (protocol 2025-03-26)
│   └── install/
│       └── installer.hpp / .cpp     # 내장 인스톨러 (`crow install --tools ...` — 8대 IDE 어댑터에 바이너리 직접 등록)
└── tests/                           # CTest 기반 단위/통합/성능/한·영 다국어 정밀도 테스트 (오프라인 100% 결정론)
```

### 6.3 SQLite 단일 파일 확장 스키마 초안 (DDL)

v1.5의 `crow.bin` 분리 파일 악몽(백업 불일치, `crow.bin.lock` Windows 파일 잠금)을 되풀이하지 않기 위해, **모든 뉴럴 벡터·시냅스 엣지·놀라움 MLP 상태는 반드시 내장 SQLite3 `crow.db` 내부에 저장**합니다.

```sql
-- 1. 기존 memories 테이블에 비파괴적 ALTER TABLE로 뉴럴 컬럼 추가 (기존 tokens/FTS5 유지!)
ALTER TABLE memories ADD COLUMN key_vec BLOB;        -- L2 정규화된 float16/int8 직렬화 벡터
ALTER TABLE memories ADD COLUMN val_vec BLOB;        -- L2 정규화된 float16/int8 직렬화 벡터
ALTER TABLE memories ADD COLUMN surprise REAL DEFAULT 1.0; -- Titans 게이트가 부여한 마지막 놀라움 점수

-- 2. SYNAPSE / STDP 방향성 시냅스 그래프 테이블
CREATE TABLE IF NOT EXISTS synapses (
    src_uid       TEXT NOT NULL,
    dst_uid       TEXT NOT NULL,
    edge_type     TEXT NOT NULL, -- 'stdp_causal' (에러->해결), 'hebbian_cofire', 'temporal'
    weight        REAL NOT NULL DEFAULT 0.1,
    eligibility   REAL NOT NULL DEFAULT 0.0, -- Titans/STDP 적격 흔적
    last_fired_at REAL NOT NULL,
    PRIMARY KEY (src_uid, dst_uid, edge_type)
);
CREATE INDEX IF NOT EXISTS idx_synapses_src ON synapses(src_uid, weight DESC);
CREATE INDEX IF NOT EXISTS idx_synapses_dst ON synapses(dst_uid);

-- 3. 레지스터별 뉴럴 상태 (Rank-1 붕괴 방지 중심 벡터 + Titans 마이크로-MLP 가중치)
CREATE TABLE IF NOT EXISTS register_state (
    register      TEXT PRIMARY KEY,
    dim           INTEGER NOT NULL,
    sample_count  INTEGER NOT NULL DEFAULT 0,
    centroid_k    BLOB,    -- float32 온라인 이동 평균 mu_k
    centroid_v    BLOB,    -- float32 온라인 이동 평균 mu_v
    surprise_mlp  BLOB,    -- 직렬화된 마이크로-MLP 가중치 + 모멘텀 S_t
    updated_at    REAL NOT NULL
);
```

### 6.4 단계별 구현 로드맵 (Phased Rollout)

- **Phase 1 — C++20 코어 프레임워크 + SQLite WAL/FTS5 호환 + 감각 피질 & Sparse Hopfield**:
  - 작업: `CMakeLists.txt` 및 내장 `sqlite3.c`(`SQLITE_ENABLE_FTS5`, `SQLITE_THREADSAFE=1`) 빌드 구성, `CrowDB` SQLite 레이어 및 6개 공개 계약 이식, `crow_encoder`(Pure C++20 `mmap` Model2Vec + 오프라인 결정론적 폴백), 온라인 중심화 + $\alpha$-entmax Sparse Hopfield + BM25 하이브리드 스코어링 구현, CLI/MCP/Hook 및 내장 `crow install` 구현.
  - 검증: `cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --config Release && ctest --test-dir build --output-on-failure` (100% 통과), 기존 Python `crow.db` 호환성 및 콜드 CLI `< 25 ms` 벤치마크 검증.
- **Phase 2 — SYNAPSE 확산 활성화 & Oja/STDP 가소성 그래프**:
  - 작업: `synapses` 테이블 구축, `ingest` 시 같은 세션 내 `에러(bug) -> 해결(arch/context)` STDP 방향성 엣지 자동 배선, 공동 회상 시 헤비안 LTP 강화(Oja 상한 유지), 회상 스코어링에 2-Hop LIF 확산 활성화(Fan Effect + k-WTA 측억제) 및 CfC/ACT-R 연속 감쇠 통합.
  - 검증: 인과 2-hop 시나리오 CTest(에러 질의 시 과거 해결책 연쇄 회상 확인), 허브 노드 독식 방지 단위 테스트 통과.
- **Phase 3 — Titans 놀라움 게이트 & CLS 수면 통합**:
  - 작업: `crow_brain`에 C++20 SIMD 마이크로-MLP + Huber 손실 놀라움 게이트 추가(`PostToolUse` 반복 노이즈 억제), `crow_sleep`으로 세션 종료/유휴/수동(`crow admin --action evolve`) 시 에피소드 클러스터링·신피질 승격·약한 시냅스 가지치기 구현.
  - 검증: 100회 반복 빌드 성공 로그 주입 시 메모리 오염 차단 검증, 수면 통합 후 시냅스 수/정밀도 유지 검증, `backup/recover` 왕복 후 뉴럴 상태 무결성 검증.
- **Phase 4 — 문서 전면 재작성 & `CHANGELOG.md` 완결**:
  - 작업: `README.md`, `AGENTS.md`, 어댑터 가이드, 스킬 문서 등 **텍스트가 들어가는 모든 설명 문서를 초보자도 단번에 이해할 수 있도록 매우 쉽고 상세하게 전면 재작성**(왜 단순 메모장이 아닌 뇌 모방 뉴럴 메모리인지, Zero-Python C++20 빌드/설치법, 5가지 뇌 메커니즘 비유, 트러블슈팅 포함). 버전 `1.5.0` 및 GitHub ID `myk1yt`(`https://github.com/myk1yt/crowmemory`) 일괄 반영. `CHANGELOG.md`에 레거시 Python/FP16 버그 진단 $\to$ 임시 텍스트 FTS5 전환과 한계 $\to$ 5대 뇌 모방 아키텍처 연구 $\to$ Native C++20 `Crow Brain v2` (`v1.5.0`) 완성까지의 전 과정 상세 기록.

### 6.5 C++20 구현 시 AI 코딩 에이전트가 반드시 피해야 할 6대 함정 (Checklist)

1. **Windows UTF-8 경로 & 콘솔 인코딩 함정**: Windows에서 한글/유니코드 경로(`OneDrive` 등)와 UTF-8 JSON 입출력을 처리할 때 `std::filesystem::path`를 `std::u8string` / `MultiByteToWideChar(CP_UTF8)`로 일관 변환하고, `main()` 시작 시 `SetConsoleOutputCP(CP_UTF8)` 및 `stdin`/`stdout` 바이너리/UTF-8 모드를 설정하십시오. CP949 깨짐을 방치하면 MCP JSON-RPC와 한글 Hook 입력이 즉시 파손됩니다.
2. **Windows `mmap` / 파일 핸들 잠금 함정 (OneDrive 환경)**: OneDrive 동기화 폴더에서 `CreateFileMapping`이나 열린 파일 핸들이 남아 있으면 파일 교체(`os.replace` / `MoveFileExW`)가 `ERROR_SHARING_VIOLATION`으로 실패합니다. 모델 `mmap`은 읽기 전용 공유(`FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE`)로 열고, 상태 파일(`.last_inject.json` 등) 교체 시에는 임시 파일 쓰기 + `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)` + 짧은 지수 백오프를 적용하십시오.
3. **SQLite 컴파일 플래그 누락 금지**: `sqlite3.c` 빌드 시 반드시 `-DSQLITE_ENABLE_FTS5`와 `-DSQLITE_THREADSAFE=1`을 켜야 기존 `memories_fts` 테이블과 멀티스레드/멀티프로세스 접근이 깨지지 않습니다. 또한 뉴럴 연산은 모두 C++ 메모리 안에서 끝낸 뒤 짧은 `BEGIN IMMEDIATE ... COMMIT` 트랜잭션만 열며(`busy_timeout=5000`), `bias_block()` 내부의 `track_stats=False` 읽기 경로는 쓰기 락을 유발하지 않아야 합니다.
4. **외부 `.bin` 분리 파일 저장 금지**: 과거 `crow.bin` + `crow.db` 이중 파일은 백업 불일치와 잠금 장애를 일으켰습니다. 모든 벡터/시냅스/MLP 상태는 `crow.db` SQLite WAL 내부에 BLOB/테이블로 저장해 `sqlite3_backup_*` API로 원자적 백업/복구가 되도록 하십시오.
5. **크로스플랫폼 SIMD 이식성 보장**: AVX2(x86_64) 또는 NEON(ARM64) 인트린직으로 벡터 연산을 가속할 때, 반드시 컴파일 타임/런타임 분기와 **동일한 결과를 내는 표준 C++20 스칼라 폴백 경로**를 함께 구현하여 Windows, macOS(Apple Silicon), Linux 환경 모두에서 빌드와 테스트가 통과하도록 하십시오.
6. **부호 반전 역설 재발 절대 금지**: 과거 `crow_core.py`처럼 부정적 기억(`polarity < 0`)의 임베딩 벡터 부호를 뒤집어 저장하거나 곱하지 마십시오. `key_vec`은 오직 **의미의 좌표**만 나타내고, 권장(`use`) vs 회피(`avoid`)는 오직 `polarity_net` 부호로만 결정되어야 실패 경험이 정확히 경고(`AVOID: ...`)로 회상됩니다.

---

## 7. 참고 문헌 (Verified Academic & Codebase Sources)

- **내부 감사 및 코드베이스 근거**:
  - `CROW_MEMORY_AI_AUDIT_AND_EVOLUTION_SPEC.md` (FP16 언더플로우, Rank-1 96.0%–99.4% 스펙트럼 붕괴, 부호 반전 역설, 중요도 래칫 339.39 실측 진단)
  - `core/crow_db.py`, `core/crow_text.py`, `core/crow_cli.py`, `core/crow_mcp_stdio.py`, `crow_core.py`, `scripts/install_plugin.py`
  - `reports/research-core-engine-report.md`, `reports/research-report-brain-memory.md`
- **외부 신경과학 & AI 메모리 논문 (2021–2026)**:
  - Ramsauer et al. (ICLR 2021), *Hopfield Networks is All You Need*, `arXiv:2008.02217`
  - Hu et al. (NeurIPS 2023), *Sparse Modern Hopfield Networks*, `arXiv:2309.12673`
  - Santos, Martins et al. (ICML 2024), *Sparse and Structured Hopfield Networks*, `arXiv:2402.13725`
  - Behrouz et al. (Google Research, 2025), *Titans: Learning to Memorize at Test Time*, `arXiv:2501.00663`
  - Behrouz et al. (2025), *MIRAS: It's All Connected — A Unified Framework for Sequence Modeling*, `arXiv:2504.13173`
  - Sun et al. (2024), *Learning to (Learn at Test Time): RNNs with Expressive Hidden States*, `arXiv:2407.04620`
  - Gutiérrez et al. (NeurIPS 2024 / ICML 2025), *HippoRAG* (`arXiv:2405.14831`) & *HippoRAG 2* (`arXiv:2502.14802`)
  - Das et al. (ICML 2024), *Larimar: Large Language Models with Episodic Memory Control*, `arXiv:2403.11901`
  - Bricken & Pehlevan (NeurIPS 2021), *Attention Approximates Sparse Distributed Memory*
  - Kleyko et al. (*ACM Computing Surveys* 2022–2023), *A Survey on Hyperdimensional Computing aka Vector Symbolic Architectures*
  - Jiang et al. (ACL 2026 Findings), *SYNAPSE: Episodic-Semantic Memory via Spreading Activation*, `arXiv:2601.02744`
  - Hasani et al. (*Nature Machine Intelligence* 2022), *Closed-form Continuous-time Neural Networks (CfC)*
