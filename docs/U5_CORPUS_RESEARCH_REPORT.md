# Crow Memory U5 Universal Semantic Corpus: 정밀 기술 연구 및 해결 방안 보고서

**문서 목적**: [U5_CORPUS_RESEARCH_BRIEF.md](file:///D:/OneDrive/Projects/Crow%20Memory/docs/U5_CORPUS_RESEARCH_BRIEF.md)에서 제기된 30개 언어 U5 의미 평가 코퍼스($30 \times 4 \times 200 = 24,000$ 케이스, 케이스당 16개 후보) 구축 불능 문제의 근본 원인을 코드베이스 레벨에서 규명하고, 품질·반(反)지름길(anti-shortcut)·데이터 분할 무결성(R10-02)을 전혀 약화하지 않으면서 30개 전 언어를 채울 수 있는 결정론적·검증 가능한 아키텍처와 실행 알고리즘을 제시한다.

---

## 1. 핵심 결론 및 코드베이스 팩트체크 (Executive Summary & VP Fact-Check)

기존 조사 과정에서 존재하던 두 가지 오해(가짜 게이트와 허브 단독 문장의 차수 처리)를 [build_u5_corpus.py](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py), [validate_u5.py](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/validate_u5.py), [scratch/u5_tally.py](file:///D:/OneDrive/Projects/Crow%20Memory/scratch/u5_tally.py) 실코드를 교차 검증하여 다음의 결정적 사실들을 확인하였다.

1. **`ATOMS < 6000`은 코퍼스 빌더의 하드 게이트가 아니다.**
   - `build_u5_corpus.py` 내부에는 `6,000`개 Atom 최소 요구치 게이트가 **존재하지 않는다**. 빌더가 실패 처리하는 유일한 조건은 30개 언어 중 하나라도 4개 셀 각 200개 케이스 + 25개 probe를 채우지 못할 때이다([build_u5_corpus.py#L1745-1757](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L1745-1757), [#L1802-1815](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L1802-1815), [#L1872-1875](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L1872-1875), [#L1972-1976](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L1972-1976)).
   - `6,000`이라는 숫자는 [scratch/u5_tally.py#L34-L35](file:///D:/OneDrive/Projects/Crow%20Memory/scratch/u5_tally.py#L34-L35)에 하드코딩된 **진단용 휴리스틱(`if len(atoms) < 6000: flags.append("ATOMS<6000")`)**에서 유래했으며, 이후 [ingest_u5_sources.py#L9-L11](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/ingest_u5_sources.py#L9-L11)이 이를 추적 지표로 인용한 것이다. ([oracle_gauntlet.py#L47-L48](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/oracle_gauntlet.py#L47-L48)의 `6,000`은 `30 languages * 200 cases` 이항 표본 크기 $n$이다.)
   - 마찬가지로 `1,600`개 paraphrase 쌍 기준은 `_census`가 `need = 2 * (N_PER_CELL + SURPLUS)`(`2 * (200 + 600) = 1,600`)으로 계산한 **예산 기반 휴리스틱**이지([build_u5_corpus.py#L1672](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L1672)), `N_PER_CELL = 200` 기준 실제 필요한 Positive 쌍은 split당 200쌍(총 400쌍 + probe 25쌍)뿐이다.

2. **단독 허브 연결 문장(Solo Hub-Linked Sentences)은 `atoms[iso]`에 속하지 않으면서 `deg >= 2`를 유지한다.**
   - `load_links`([build_u5_corpus.py#L789-L832](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L789-L832))는 `universe`(`LANGUAGES | {"eng"}`) 내부의 모든 링크에 대해 `deg[sid]`를 증가시킨다.
   - `build_atoms`([build_u5_corpus.py#L835-L884](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L835-L884))는 한 허브에 같은 언어 문장이 2개 이상 모이거나(`len(members) >= 2`), 같은 언어 간 직접 링크(`same[iso]`)가 있을 때만 `union()`을 호출하여 `atoms[iso]`에 등록한다.
   - 따라서 영어 또는 제3언어 허브 2개 이상과만 1:1로 연결되고 동언어 번역 짝이 없는 **단독 허브 연결 문장 `s`**는 `atoms[iso]`와 `atom_of[iso]`에 **전혀 들어가지 않지만**, `neg_order[iso]`([build_u5_corpus.py#L1144-L1159](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L1144-L1159))와 `AliveIndex`에는 **그대로 포함되어 `deg(s) >= 2`를 보존한다**.
   - 결정적으로 `Claims.deliver`([build_u5_corpus.py#L969-L976](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L969-L976))는 `self.atom_of.get(sid)`가 `None`일 때 **어떤 Atom도 잠그지 않고 오직 자기 자신(`sid`, `norm`)만 소비**한다. 즉, `deg >= 2`인 Negative 공급원이 반드시 Atom 내부 문장으로만 제한되는 것은 아니다.

3. **`held_out.paraphrase = 0/200` 고갈의 주범은 물리적 Atom 절대량 부족 이전에 `build_u5_corpus.py`의 4대 구조적 결함이다.**
   - **결함 1 (Phase 1 선점 영구 잠금)**: `try_pair`([build_u5_corpus.py#L1594-L1614](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L1594-L1614))가 실제 필요한 200쌍 외에 `SURPLUS = 600`쌍(셀당 최대 800쌍, 총 3,200쌍)까지 Phase 1에서 미리 `claims.deliver`로 잠근다. `Claims`에는 **롤백(unclaim) 기능이 없어** Phase 2에서 스킵되거나 200건 달성 후 남은 미사용 잉여 쌍이 **셀당 최대 600쌍(총 최대 3,600 `iso` 문장 + 1,200 `eng` 문장, 최대 2,400 `iso` Atom + 1,200 `eng` Star)**을 영구 폐기한다.
   - **결함 2 (Split-Major 순차 독점)**: Phase 2([build_u5_corpus.py#L1765-L1766](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L1765-L1766))가 `(selection, cross)` $\to$ `(selection, paraphrase)` $\to$ `(held_out, cross)` $\to$ `(held_out, paraphrase)` 순으로 실행된다. `selection.paraphrase`가 먼저 3,000개의 `iso` Negative를 뽑으면서 최대 3,000개 Atom(각 Atom의 모든 멤버, 최대 64개씩)을 통째로 `selection`으로 잠그고, `selection.cross`는 3,000개 `eng` Negative를 뽑으면서 `adj[eng_sid]`로 연결된 모든 `iso` 문장에 `selection` 마크를 찍어 `held_out.paraphrase`를 0/200으로 아사시킨다.
   - **결함 3 (`AliveIndex` 비동기화)**: `Claims.deliver`([#L959](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L959))는 전달된 `sid` 한 개만 `alive[lang].discard(sid)`하고, 같은 Atom 멤버나 `dn` 중복 텍스트, `adj` 마킹 문장은 제거하지 않는다. 이로 인해 `draw_negs`의 사전 점검이 잔여 풀을 과대평가하고, `quota_fill_seeded`가 실패하며 예약 쌍 800개를 헛되이 소진한다.
   - **결함 4 (4D 독립 쿼터의 기하학적 충돌과 Greedy 교착)**: `draw_quotas`([#L319-L324](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py#L319-L324))가 `sign`, `sid`, `deg`, `len` 4개 컷을 독립 난수로 뽑아 `q_sid < pos_sid`일 때 `(above, close)` 사분면이 공집합이 되는 등 $1 - 136/256 = 46.875\%$의 쌍이 기하학적으로 불가능해지며, Greedy 탐색이 실현 가능한 쌍의 ~42%에서도 교착에 빠진다.

**최종 권고 요약**:
RQ1/RQ2(교차 분할 Negative 전용 Atom 공유)와 R2(동일 셀 내 Negative 재사용)는 각각 **결정론적 Negative 지시자 부채널**과 **빈도(Frequency) 오라클**을 열어 기존 오라클 바운드를 위반하므로 **1차 해법으로 채택해서는 안 된다**. 대신 **외부 데이터 없이(Zero External Data) R10-02를 100% 준수하는 4단계 파이프라인 개편**을 1차 해법으로 권장한다:
1. **Stratified 50/50 Split Pre-Partitioning** (Atom·Star·단독 문장을 사전 계층화하여 양쪽 Split에 균등 배분)
2. **Lazy Transactional Claiming** (Phase 1 무잠금 후보 정렬, Phase 2에서 15개 Negative 확보 시에만 커밋하여 `SURPLUS=600` 낭비 0으로 축소)
3. **Synchronized `AliveIndex`** (Atom 잠금·텍스트 중복·`adj` 마킹 즉시 풀에서 제거)
4. **Global Constrained Bipartite / Min-Cost Flow Matching** (Greedy 탐색을 Python 표준 라이브러리 기반 Dinic Unit Flow 또는 Warm-Started Successive Shortest Path 기반 Mahalanobis Min-Cost Flow로 대체)

---

## 2. 권장 아키텍처 설계 (Recommended Design)

본 설계는 기존 오라클 게이트(`oracle_gauntlet.py`), 검증기(`validate_u5.py`), R8-01/R8-10/R10-02 무결성 규칙을 단 하나도 완화하지 않으면서 가용 자원을 극대화하고 탐색 교착을 제거한다.

```
[Tatoeba Pinned Snapshot]
        │
        ▼
[1. Stratified 50/50 Pre-Partitioning]
   ├── Atoms (2..64 members) & Eng-Stars: (size, mean_deg, mean_sid) 계층화 후 50:50 배정
   └── Solo Hub-Linked & Degree-0 Sids: (deg_bucket, len_bucket, sid_quantile) 계층화 후 50:50 배정
        │
        ▼  (Split 간 100% Atom / Star / Text / Adj 분리 확정)
[2. Lazy Candidate Ranking (무잠금 Phase 1)]
   ├── 각 Split 내에서 Cross / Paraphrase 후보 쌍을 결정론적 해시로 순위화 (Claims.deliver 호출 안 함)
   └── Probe(25개)는 별도 5% 사전 격리 버퍼에서 즉시 확정
        │
        ▼
[3. Transactional Case Commit + Synchronized AliveIndex]
   ├── Split별로 독립 실행 (selection과 held_out 간 경합 원천 차단)
   ├── 케이스 커밋 성공 시에만 (q, pos, neg[15])를 일괄 Claims.deliver
   └── deliver 시 atom 멤버 전체, norm 중복, adj 이웃을 alive[lang]에서 즉시 discard
        │
        ▼
[4. Global Constrained Flow Matching (셀 단위 200 x 15 = 3,000 매칭)]
   ├── Formulation A: Two-Level Orthant-Decomposed Dinic Unit Flow (기존 4D 쿼터 100% 유지)
   └── Formulation B: Warm-Started SSP Mahalanobis Min-Cost Flow (공변량 공동 균형)
```

### 핵심 설계 요소 상세

1. **Stratified 50/50 Split Pre-Partitioning (사전 계층화 양분)**:
   - 기존 `pick_split`이 쌍(pair) 단위로 순차 선점하던 방식을 폐기하고, 전체 `atoms[iso]`, `eng` stars, 그리고 단독 문장(`atom_of`에 없는 `deg >= 1` 및 `deg == 0` 풀)을 **구성 단계에서부터** `(atom_size_bin, max_deg_bin, median_sid_decile)` 기준으로 정렬한 뒤 교대(ABBA 패턴 + 결정론적 해시 타이브레이크)로 `selection`과 `held_out`에 50:50 사전 배정한다.
   - 단, 한 `iso` Atom의 `hubs`가 다른 `eng` Star와 연결되어 R10-02(`validate_u5.py#L525-536`)에서 교차 충돌을 일으키지 않도록, **이분 그래프 연결 요소(외부 `eng` 허브까지 포함한 확장 컴포넌트)** 또는 적어도 `cross`에 쓰일 `eng` Star와 연결된 `iso` Atom을 같은 Split에 묶거나 사전에 양립 불가능한 교차 간선 보유 문장을 분리 마킹한다.
2. **Lazy Transactional Claiming (지연 트랜잭션 커밋)**:
   - Phase 1의 `try_pair`가 `claims.deliver`를 미리 호출하지 않고, 읽기 전용 검증(`can_deliver` + `leak_free`)만 통과한 후보 리스트를 생성한다.
   - Phase 2에서 해당 케이스의 15개 Negative 매칭이 성공한 경우에만 트랜잭션 단위로 `(q, pos, neg_1..neg_15)`를 `claims.deliver`로 확정한다. 실패한 케이스는 단 하나의 문장이나 Atom도 잠그지 않고 다음 후보로 넘어간다.
   - 이 변경만으로 셀당 최대 600쌍(`SURPLUS=600`)에 달하던 미사용 쌍의 영구 잠금(**최대 4,800문장, 최대 2,400 `iso` Atom, 1,200 `eng` Star 낭비**)이 **완전히 0으로 소멸**하며, `nob`의 인위적 `1,600`쌍 제약도 `400쌍 + alpha`의 실수요 범위로 내려간다.
3. **Synchronized `AliveIndex` (실시간 동기화)**:
   - `Claims.deliver` 실행 시 `sid` 단일 제거(`alive[lang].discard(sid)`)에 그치지 않고, `dn[norm]`에 의해 차단되는 동일 정규화 텍스트 문장들, `atom["_split"]` 잠금으로 반대 Split에서 영구 배제되는 Atom 내 타 멤버들(Split별 `AliveIndex` 분리 운영 시 즉시 반영), 그리고 `adj[e]` 마킹 대상을 즉시 해당 Split의 `AliveIndex`에서 제거한다.
   - 이를 통해 `AliveIndex`의 카디널리티가 항상 **실제 배달 가능한 살아있는 후보 수**와 100% 일치하게 된다.
4. **Solo-Sentence First Allocation (단독 허브 문장 우선 소비)**:
   - `atoms[iso]`에 속하지 않으면서 `deg >= 2`인 단독 허브 문장은 소비 시 자기 자신(`sid`) 1개만 소모하고 Atom을 잠그지 않는다. 반면 `atoms[iso]` 내부 문장을 Negative로 쓰면 그 Atom의 타 멤버들이 잠기거나(현행) 혹은 Paraphrase Positive 후보 쌍 자체가 파괴된다(`q/pos` 잠식).
   - 단, Solo 문장을 우선 사용하되 `deg` 분포나 `sid` 분포가 편향되지 않도록 **동일한 가중치/쿼터 공간 내에서 타이브레이크 우선순위**로만 배치해야 한다(Section 9의 그래프 특징 비대칭성 참조).
5. **Global Constrained Flow Matching (전역 유량 매칭)**:
   - 케이스별 순차 Greedy 탐색(`quota_fill_seeded`)을 제거하고, 200개 케이스 전체(3,000개 슬롯)를 한 번에 전역 유량 네트워크로 매칭하여 조합적 교착을 해소한다(상세 알고리즘은 Section 5 참조).

---

## 3. 누수 채널 수학적 증명 및 RQ1 / RQ2 / R2 기각 근거

### 3.1 RQ1 & RQ2의 치명적 결함: 교차 분할 Atom 공유가 만드는 결정론적 Negative 지시자

RQ1과 RQ2는 *"Query와 Positive(`P`-atoms)는 Split 간 100% 분리하되, Negative(`N`-only atoms)는 동일한 Atom 내 서로 다른 문장을 `selection`과 `held_out` 양쪽에서 나누어 쓰자"*는 아이디어이다. 언뜻 보기에는 두 Split 간 텍스트 문자열이 겹치지 않고 Positive 가족도 분리되므로 누수가 없어 보이지만, **정보이론적·그래프론적으로 치명적인 100% 결정론적 부채널(Side-Channel)**을 생성한다.

#### 증명 (Deterministic Negative-Indicator Side-Channel)
- 어떤 Split $S \in \{\text{selection}, \text{held\_out}\}$와 반대 Split $\bar{S}$를 생각하자.
- 규칙상 모든 Positive와 Query는 Split 배타적 `P`-atom에 속하므로 다음이 항등적으로 성립한다:
  $$\forall c \in \text{Pool}_{\bar{S}}: \quad \text{is\_pos}(c) \implies \text{atom}(c) \cap V_S = \emptyset$$
- 대우(Contrapositive)를 취하면 다음과 같다:
  $$\text{atom}(c) \cap V_S \neq \emptyset \implies \neg\text{is\_pos}(c) \quad (\text{확률 } 1.0)$$
- 즉, `held_out`의 후보 16개 중 `selection`에 등장한 문장과 **같은 Atom(동일 번역/패러프레이즈 가족)**에 속한 문장 $c$가 발견되면, 그 후보는 **단 한 번의 예외도 없이 100% Negative**이다.
- `held_out` 내 Negative 중 비율 $p_{\text{shared}}$가 `selection`이 이미 터치한 Atom에서 추출되었다고 할 때, 오라클 `xsplit_atom_excl`이 해당 $15 \cdot p_{\text{shared}}$개 후보를 소거하고 나머지 후보 중 무작위 선택할 경우 기대 Recall은 다음과 같다:
  $$\mathbb{E}[\text{R@1}] = \frac{1}{1 + 15(1 - p_{\text{shared}})}, \qquad \mathbb{E}[\text{R@3}] = \min\!\left(1, \; \frac{3}{1 + 15(1 - p_{\text{shared}})}\right)$$
- **임계치 위반 수치**:
  - `oracle_gauntlet.py#L45`의 `PANEL_MACRO_R3_MAX = 0.2018`을 초과하는 최소 공유 비율은 $3 / (1 + 15(1 - p)) > 0.2018 \implies p_{\text{shared}} > \mathbf{0.0757}$ (불과 7.6%)에 불과하다.
  - $p_{\text{shared}} = 0.25$일 때 $\mathbb{E}[\text{R@3}] = 3 / 12.25 = \mathbf{0.2449} > 0.2018$.
  - Atom이 부족한 희소 언어(`nob`, `ben`, `kor` 등)에서 $p_{\text{shared}} = 0.80$에 도달하면 $\mathbb{E}[\text{R@3}] = 3 / 4 = \mathbf{0.7500}$으로 치솟는다.
- 더욱이 그래프 ID를 숨긴 순수 텍스트 평가 모델조차도, `selection`에 노출된 문장들과 어휘적·의미적으로 동일한 패러프레이즈(`xsplit_char4g` 또는 임베딩 근접도)를 갖는 `held_out` 후보는 **모두 Negative**라는 구조적 편향을 학습·악용할 수 있다. 이는 `validate_u5.py`의 R10-02(`len(roles) <= 1`) 불변식도 정면으로 위반한다.

### 3.2 R2 (동일 셀/분할 내 Negative 재사용)의 취약성: 빈도(Frequency) 오라클

만약 `selection`과 `held_out`은 R10-02대로 100% 분리하고, 대신 같은 셀(`held_out.paraphrase` 등) 안에서 Negative 문장 재사용을 허용하면 어떻게 되는가?

- 한 셀의 200개 케이스에서 Positive는 각 1회씩만 등장하고($f_{\text{cell}}(\text{pos}) = 1$), 비율 $1 - p_1$의 Negative는 2회 이상 재사용된다고($f_{\text{cell}}(\text{neg}) \ge 2$) 가정하자.
- 오라클 `freq_asc`(셀 내 등장 빈도 오름차순)의 기대 $\text{R@3}$는 $\frac{3}{1 + 15 p_1}$이다.
  - `PANEL_MACRO_R3_MAX = 0.2018`을 통과하려면 $p_1 \ge \mathbf{92.4\%}$여야 하고, `WORST_LANG_R3_MAX = 0.2979`를 통과하려면 $p_1 \ge \mathbf{60.5\%}$(셀당 최소 1,815개의 1회용 고유 Negative 필요)여야 한다.
- 만약 `deg == 0`인 1회용 싱글톤으로 $p_1$을 채우고 `deg >= 1` 문장만 재사용하면, 결합 오라클 `joint_freq_deg` = `(f_cell(c) > 1, deg(c) == 0)`에 의해 **$\text{R@1} = 1.000$**으로 즉각 파훼된다.
- 반대로 빈도를 동일하게 맞추기 위해 **Positive(`pos_k`)를 다른 케이스 $i$의 Negative로 재사용**하면(`f_cell == r` 상수화), 케이스 $i$의 후보 중 `pos_k`는 셀 내 다른 쿼리 $q_k \in Q_{\text{cell}} \setminus \{q_i\}$와 의미적으로 짝을 이루는 반면 진짜 정답 `pos_i`는 오직 $q_i$와만 짝을 이루는 **Cross-Case Query-Matching 누수(`xcase_q_atom`, `xcase_q_lex`)**가 발생한다.
- 따라서 **1-use-per-sentence 원칙을 유지하는 것이 최우선**이며, 재사용은 최후의 불가피한 수단으로만 극소수 한도 내에서(그리고 Positive 포함 균형 검증 후) 검토되어야 한다.

### 3.3 권장 설계가 보장하는 무결성 증명

1. **R8-01 (Global Normalized-Text Disjointness)**: 사전 양분 시 정규화 텍스트(`norm`)의 동치류 단위로 Split을 배정하므로 `global_sel & global_held == empty`가 100% 성립한다.
2. **R8-10 (Probe Disjointness)**: 전체 언어 자원 중 5%의 Atom·단독 문장을 `probe` 전용으로 먼저 격리하므로 `probe`와 `selection`/`held_out` 간 교차가 0이다.
3. **R10-02 (Source-Group / Hub Disjointness)**: `atoms[iso]` 전체와 `eng` Star, `adj` 이웃까지 확장 연결 성분 단위로 Split에 배정하므로 `validate_u5.py#L512-536`의 `len(roles) <= 1` 검사를 100% 통과한다.
4. **기존 13개 Content-Free 오라클 & Split Parity (O9)**: Formulation A(Dinic Flow)는 기존 GAHS v5 쿼터(`sign`, `sid`, `deg`, `len`)를 **정확히 보존**하므로 13개 오라클의 기대값은 순수 무작위 수준($\text{R@1}=0.0625, \text{R@3}=0.1875$)에 고정된다. 또한 사전 50:50 계층화 분할 덕분에 `selection`이 고차수/대형 Atom을 독식하는 비대칭성이 사라져 `SPLIT_PARITY_MAX = 0.5183`을 안정적으로 준수한다.

---

## 4. 11개 차단 언어 Fillability 분석

### 4.1 11개 차단 언어 실측 인벤토리 (`scratch/u5_tally.out`)

[scratch/u5_tally.out](file:///D:/OneDrive/Projects/Crow%20Memory/scratch/u5_tally.out#L2-L36) 및 [coder-report-u5-surplus-k3d1agent.md](file:///D:/OneDrive/Projects/Crow%20Memory/docs/261128_0002_session_universal-language-semantic/coder-report-u5-surplus-k3d1agent.md#L66-L84)에서 확인된 11개 언어의 정확한 수치는 다음과 같다.

| ISO | 언어명 | 전체 문장 풀 (`Pool Size`) | `Atom Count` (`2..64` 멤버) | `Paraphrase Pairs` | `Cross Pairs` | 현행 A-Path 상태 | 권장 설계 적용 후 예상 상태 및 핵심 근거 |
|:---:|:---:|---:|---:|---:|---:|:---|:---|
| `yid` | Yiddish | 27,568 | 5,373 | 10,778 | 59,704 | `held_out.para: 0/200` | **충족 (외부 데이터 불필요)** — 5,373 Atoms + 10,778 쌍은 400쌍(split당 200) 대비 26배 초과. 잉여 선점(2,400 Atom 낭비) 제거만으로 여유 통과 |
| `cmn` | Chinese | 83,698 | 4,880 | 7,447 | 144,944 | `held_out.para: 0/200` | **충족 (외부 데이터 불필요)** — 문장 풀 83,698개, Cross 쌍 144,944개. 50/50 사전 분할 시 split당 ~2,440 Atoms + 대규모 solo `deg>=2` 풀 가용 |
| `ara` | Arabic | 68,346 | 4,613 | 8,541 | 92,740 | `held_out.para: 0/200` | **충족 (외부 데이터 불필요)** — 4,613 Atoms, 8,541 쌍, Cross 쌍 92,740개. 선점 낭비 제거 및 사전 분할로 충분 |
| `vie` | Vietnamese | 33,233 | 3,809 | 6,176 | 43,800 | `held_out.para: 0/200` | **충족 (외부 데이터 불필요)** — 3,809 Atoms, 6,176 쌍, Cross 쌍 43,800개. split당 ~1,904 Atoms로 200쌍 + 잔여 풀 충분 |
| `bul` | Bulgarian | 25,698 | 3,610 | 7,220 | 36,770 | `held_out.para: 0/200` | **충족 (외부 데이터 불필요)** — 3,610 Atoms, 7,220 쌍, Cross 쌍 36,770개. |
| `ron` | Romanian | 42,155 | 3,415 | 5,098 | 64,984 | `held_out.para: 0/200` | **충족 (외부 데이터 불필요)** — 3,415 Atoms, 5,098 쌍, Cross 쌍 64,984개. |
| `hin` | Hindi | 16,305 | 2,241 | 4,521 | 25,402 | `held_out.para: 0/200` | **높은 확률로 충족 (센서스 검증 대상)** — 2,241 Atoms, 4,521 쌍, Cross 25,402쌍. split당 ~1,120 Atoms + solo `deg>=2` 활용 시 3,000 Negative 확보 가능성 높음 |
| `ind` | Indonesian | 28,361 | 1,716 | 2,671 | 48,164 | `held_out.para: 0/200` | **높은 확률로 충족 (센서스 검증 대상)** — Atom은 1,716개이나 문장 수(28,361)와 Cross 쌍(48,164)이 매우 풍부하여 solo `deg>=2` 공급이 넉넉할 가능성 높음 |
| `kor` | Korean | 15,407 | 1,434 | 3,529 | 21,912 | `held_out.para: 0/200` | **경계 구간 (센서스 필수)** — 1,434 Atoms, 3,529 쌍, 문장 15,407개. Cross 쌍(21,912) 대비 solo `deg>=2` 문장 수 및 4D 쿼터 교차 밀도 실측 필요 |
| `ben` | Bengali | 15,795 | 1,051 | 2,542 | 17,736 | `held_out.para: 0/200` | **경계 구간 (센서스 필수)** — 1,051 Atoms, 2,542 쌍, Cross 쌍 17,736개. Atom 내부 비싱글톤만으로는 부족하므로 solo `deg>=2` 문장의 실제 개수 확인 필수 |
| `nob` | Norwegian Bokmal | 18,738 | 1,034 | 1,573 | 27,368 | `PARA_CENSUS_UB<need` + `0/200` | **가장 취약 — 정밀 센서스 필수 (최우선 검증 대상)** — Paraphrase 쌍 1,573개는 `400쌍(split당 200)` 요구량의 약 4배이므로 Lazy Claiming으로 1,600 게이트 문제는 즉시 해소됨. 단, 전체 18,738문장 중 `deg >= 2` (특히 `deg > deg(pos)`)인 비중복 solo 문장이 양쪽 Split 합계 **최소 3,000개 이상** 실존하는지가 관건임 |

### 4.2 왜 `nob`와 `ben`에서 "Solo `deg >= 2` 센서스"가 결정적인가?

기존 `u5_tally.out`은 `Atoms`와 `Pool Size`만 집계했지, **`deg(s)` 분포별로 `solo` 문장(Non-atom `deg >= 1` 문장)이 몇 개 존재하는지**는 측정하지 않았다.
- 만약 `nob`의 `atoms[nob]`(1,034개)만 계산하면 젠센 부등식에 의해 Atom 내 전체 문장 수는 최대 약 $2,394$개에 불과하며, 여기서 Query/Positive 1,225개를 빼면 `1,169 < 3,000`이 되어 불가능해 보인다.
- 그러나 `nob`에는 `Cross Pairs = 27,368`이 존재하며, 전체 풀은 `18,738`문장이다. **동언어 번역 짝은 없지만 영어 및 타 언어 허브 2개 이상과 연결된 solo 문장(`deg >= 2`)**이 `18,738`개 중에 최소 `2,000~3,000`개 이상 포함되어 있다면(기대 요구량: 전체 양쪽 split `paraphrase`의 $\mathbb{E}[\text{deg}>\text{deg}(\text{pos})] \approx 3,000$개에서 Atom 여유분을 뺀 나머지), **외부 데이터 없이도 `nob`까지 30개 전 언어 200/200 달성이 가능**하다.
- 반대로 실측 센서스 결과 `nob`나 `ben`의 `deg >= 2` 전체 고유 문장(Atom 멤버 + Solo 합산, Query/Positive 제외)이 `3,000`개에 물리적으로 미달한다면, 이는 Section 9에서 명시한 **수학적 비양립성(Mathematical Incompatibility)**에 해당하며 그때는 Section 8의 조건부 외부 병렬 소스 보강이 유일한 해법이 된다.

---

## 5. 결정론적 알고리즘 및 복잡도 추정 (RQ3 / RQ4)

Python 표준 라이브러리(`array`, `collections.deque`, `heapq`)만 사용하여 Greedy 교착(`~42%` 실패)을 해결하는 두 가지 전역 유량(Global Flow) 정식화를 제시한다. (참고: Cross-split Atom 배타성 자체를 Flow 안에 넣으면 NP-hard가 되므로, 반드시 **Step 1의 50/50 계층화 분할 이후 각 셀(200 케이스 $\times$ 15 = 3,000 유량) 단위로 독립 실행**한다.)

### Formulation A: Two-Level Orthant-Decomposed Dinic Unit Flow (기존 4D 쿼터 100% 호환)

`draw_quotas`의 4개 독립 1D 쿼터 $(k_i, m_i, g_i, u_i)$를 그대로 유지하면서 Greedy 교착을 없애는 2단계 알고리즘이다.

1. **Level 1 (Case-Local 16-Orthant Feasibility Check)**:
   - 각 케이스 $i \in \{1,\dots,200\}$에 대해 4개 조건(`sign` $\times$ `sid` $\times$ `deg` $\times$ `len`)의 교집합인 16개 사분면(orthant) $c \in \{0,\dots,15\}$별 가용 후보 수 $S_{i,c}$를 카운트한다.
   - 16개 변수 $x_{i,c} \in \mathbb{Z}_{\ge 0}$가 다음 4개 마진 합과 용량 상한 $0 \le x_{i,c} \le S_{i,c}$를 만족하는지 작은 16-변수 정수 해(또는 소형 8-노드 Max-Flow / 백트래킹)로 검증한다($< 0.1\text{ ms}$/케이스).
   - 만약 기하학적 충돌(예: `q_sid < pos_sid`로 인한 $k_i + m_i > 15$)로 해가 없으면 해당 쌍을 **아무 잠금 없이(Lazy)** 즉시 건너뛴다.
2. **Level 2 (Cell-Wide Bipartite Dinic Max-Flow)**:
   - 선택된 200개 케이스의 활성 `(case i, orthant c)` 노드($x_{i,c} > 0$, 최대 3,000개, 실무 평균 ~1,200개)를 생성한다.
   - 각 활성 `(i, c)`에서 해당 사분면에 속하는 후보 중 결정론적 해시 순서로 상위 $d = 20$개(희소 사분면은 전량)의 고유 정규화 텍스트 `norm_j` 노드로 용량 1 간선을 연결한다.
   - **네트워크 크기**:
     - 정점 $|V|$: 소스 $s$(1) + 활성 `(i, c)`($\le 3,000$) + 후보 `norm_j`($\le 60,000$) + 싱크 $t$(1) $\implies \mathbf{|V| \le 63,002}$.
     - 간선 $|E|$: $s \to (i,c)$ ($\le 3,000$, cap $x_{i,c}$) + $(i,c) \to \text{norm}_j$ ($\le 60,000$, cap $1$) + $\text{norm}_j \to t$ ($\le 60,000$, cap $1$) $\implies \mathbf{|E| \le 123,000}$, 목표 유량 $F = 3,000$.
   - **동일 케이스 내 중복 방지**: 한 케이스 $i$의 서로 다른 사분면 $(i, c_1), (i, c_2)$는 정의상 16개 사분면이 서로소(mutually exclusive)이므로 동일한 `norm_j`로 간선을 가질 수 없다! 따라서 `norm_j -> t` 용량 1만으로 **케이스 내 15개 중복 방지 + 셀 전체 1-use-per-sentence가 동시에 보장**된다.
   - **Atom 및 `adj` 제약 처리**: 사전 50/50 분할로 Split 간 Atom 충돌은 이미 0이며, 만약 동일 Split 내에서 `norm_j`가 여러 문장 중 한 Atom을 잠가야 한다면(단독 문장이 아닌 경우), `norm_j` 노드를 `atom_k -> t` (용량 $C_{\text{atom}}$)로 한 층 더 거치게 하거나, `paraphrase` `(q, pos)` Atom만 사전에 `P`-전용으로 비워두어 Negative가 `q/pos`를 훼손하지 않도록 분리한다.
   - **시간 및 메모리 복잡도 (Pure Python stdlib)**:
     - 단위 용량 이분 그래프에서 Dinic 알고리즘의 이론 상한은 $O(E \sqrt{V})$이나 실제로는 5~20회 BFS 레벨 그래프 탐색으로 종료되어 **셀당 $< 0.5\text{ s}$** 소요.
     - 평탄화된 `array('i')` CSR 인접 리스트 사용 시(역간선 포함 약 246,000개 반간선) **RAM 사용량 $\approx 4\text{–}20\text{ MB}$**.

### Formulation B: Warm-Started Mahalanobis Min-Cost Max-Flow (RQ3 / RQ7 대안)

4개 독립 이산 컷 대신 연속 공변량 공간에서 `(log(1 + |sid - q|), len - q, deg)`의 다변량 마할라노비스 거리 $w_{ij} = (\mathbf{z}_j - \mathbf{z}_{\text{pos},i})^\top \Sigma^{-1} (\mathbf{z}_j - \mathbf{z}_{\text{pos},i})$를 최소화하면서 1D `sign` 쿼터($k_i$개 above, $15 - k_i$개 below)만 정확히 강제하는 모델이다.
- **네트워크 크기**:
  - 정점 $|V|$: $2 + 400 \text{ (case }\pm\text{)} + (\le 20,000\text{ 후보}) = \mathbf{\le 20,402}$.
  - 간선 $|E|$: $400 + 20,000 + 20,000 = \mathbf{\le 40,400}$ (케이스당 상위 $d = 50\text{–}100$ 근접 후보).
- **복잡도**: Greedy 초기 배정으로 90%+ 유량을 선채운 뒤 잔여 유량($\sim 50\text{–}300$)에 대해서만 `heapq` 기반 Successive Shortest Path(Johnson 포텐셜)를 실행하면 **셀당 $\sim 0.3\text{–}1.5\text{ s}$**, **메모리 $< 10\text{ MB}$**로 동작한다.
- **참고**: Formulation B를 쓸 경우 기존 `oracle_gauntlet.py`의 13개 오라클뿐만 아니라 **다변량 로지스틱/GBDT 오라클(`mv_logreg`)까지 동시에 0.1875 근방으로 억누르는 장점**이 있으나, 이산 랭크 분포 균등성이 깨지지 않도록 케이스별 반경 내 무작위 교란(jitter)을 동반해야 한다. 따라서 **1차 구현은 Formulation A를 권장**하며, 다변량 오라클 방어가 필요할 시 Formulation B로 확장한다.

---

## 6. Atom / Split / Negative-Claiming 규칙 변경 명세

`validate_u5.py`의 R10-02 규칙(`len(roles) <= 1`, `oversized` 배제)과 `oracle_gauntlet.py`의 게이트는 **단 한 줄도 완화하지 않는다**. 변경 대상은 오직 [build_u5_corpus.py](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/build_u5_corpus.py) 내부의 할당 및 동기화 로직이다.

| 구성 요소 | 현행 (`build_u5_corpus.py`) | 변경 후 (권장 설계) | 근거 및 효과 |
| :--- | :--- | :--- | :--- |
| **Split 배정 단위** | `pick_split` (`#L1575-1588`)이 Phase 1에서 쌍 단위로 동적 배정 | **컴포넌트 단위 사전 50/50 계층화 배정** (`atoms[iso]`, `eng` stars, solo 문장을 크기·차수·SID 분위수로 계층화하여 `split_of_unit` 확정) | `selection`의 선점 독점 및 `split_parity` 편향 원천 차단 |
| **Phase 1 예약** | `try_pair` (`#L1594-1614`)에서 최대 800쌍(`SURPLUS=600`)을 즉시 `claims.deliver` | **무잠금 후보 필터링 (`rank_pairs`)**: `claims.deliver` 호출 없이 읽기 전용으로 실현 가능 후보 리스트만 정렬 | 미사용 `SURPLUS=600`으로 인한 최대 4,800문장 / 2,400 Atom 영구 낭비 제거 |
| **Phase 2 실행 순서** | Split-major 순차 (`#L1765-1766`) | **Split 독립 실행**: 사전 분할되어 자원이 겹치지 않으므로 `selection`과 `held_out`이 서로를 침범 불가 | `selection.paraphrase` $\to$ `held_out.paraphrase` 아사 제거 |
| **Negative 커밋** | `quota_fill_seeded` (`#L596-694`) Greedy 탐색 | **Two-Level Dinic Unit Flow + Transactional Commit**: 셀 전체 200케이스 매칭 성공 시에만 `claims.deliver` 일괄 커밋 | Greedy 교착(~42% 실패) 해소; 실패 시 자원 낭비 0 |
| **동일 Split Atom 충돌** | 동일 Split 내 타 Atom 멤버가 `N`으로 소비된 후 다른 `P` 쌍을 깨뜨릴 수 있음 | **P/N 역할 분리**: 각 Split 내 `paraphrase` `(q, pos)`로 선택될 200+쌍의 Atom은 `P-reserved`로 먼저 떼어두고, 나머지 Atom과 **solo `deg>=2` 문장**을 `N` 풀로 사용 | Positive 쌍 보호 + Solo 문장의 무잠금(`atom_of is None`) 이점 극대화 |
| **`AliveIndex` 동기화** | `deliver` (`#L959`)에서 `sid` 1개만 `discard` | **Split별 `AliveIndex` + 전파 삭제**: `deliver` 시 `norm` 중복, Atom 타 멤버, `adj` 마킹 대상을 모두 `discard` | 사전 카운트와 실제 `eligible()` 100% 일치 |

---

## 7. 새로운 적대적 오라클 및 반증 테스트 (Adversarial Oracles)

기존 [oracle_gauntlet.py#L68-L123](file:///D:/OneDrive/Projects/Crow%20Memory/scripts/universal_eval/oracle_gauntlet.py#L68-L123)의 13개 Content-Free 오라클, 2개 어휘 베이스라인, Split-Parity(O9) 및 `src_domain_oracles.py`에 더하여, 설계의 허점을 반증(Falsify)하기 위해 다음 **7종의 적대적 오라클**을 추가해야 한다. 모든 오라클은 기존 동결 바운드(`PANEL_MACRO_R3_MAX = 0.2018`, `PANEL_MACRO_R1_MAX = 0.0713`, `WORST_LANG_R3_MAX = 0.2979`, `SPLIT_PARITY_MAX = 0.5183`)를 통과해야 한다.

1. **`freq_asc` / `freq_desc` (후보 등장 빈도 오라클)**:
   - 점수: 셀 내 등장 횟수 $f_{\text{cell}}(c) = |\{i \in \text{cell} : c \in \{\text{pos}_i\} \cup \text{neg}_i\}|$ (및 Split 내 $f_{\text{split}}(c)$) 오름차순/내림차순.
   - 목적: Negative 재사용(R2)이나 중복 누수가 도입될 경우 즉각 적발. (권장 설계의 1-use-per-sentence에서는 모든 $f_{\text{cell}}(c) \equiv 1$이므로 순수 타이브레이크.)
2. **`xsplit_atom_excl` & `xsplit_char4g` (교차 분할 Atom·텍스트 중첩 오라클)**:
   - 점수: $c \in \text{Split } S$에 대해 $\mathbb{I}[\text{atom}(c) \cap V_{\bar{S}} \neq \emptyset]$ (그래프 오라클) 및 $\max_{u \in V_{\bar{S}}} \text{char4g\_jaccard}(c, u)$ (텍스트 프록시).
   - 목적: RQ1/RQ2와 같은 교차 분할 `N`-atom 공유나 유사 문장 누출을 즉각 반증.
3. **`xcase_q_atom` & `xcase_q_lex` (교차 케이스 쿼리 매칭 오라클)**:
   - 점수: 케이스 $i$의 후보 $c$에 대해 $\mathbb{I}[\exists q_k \in Q_{\text{cell}} \setminus \{q_i\} : \text{atom}(c) = \text{atom}(q_k)]$ (및 어휘 유사도 최댓값).
   - 목적: 다른 케이스의 Positive를 Negative로 재활용해 빈도를 숨기는 편법을 적발.
4. **`joint_freq_deg` (빈도-차수 결합 오라클)**:
   - 점수: `(f_cell(c) > 1, deg(c) == 0, tid)`.
   - 목적: `deg == 0`은 1회용으로, `deg >= 1`은 재사용으로 채우는 하이브리드 편법 적발.
5. **`solo_vs_atom_indicator` (단독 문장 대 Atom 소속 지시자 오라클 — 권장 설계 전용 자기 검증 테스트)**:
   - **중요**: 본 보고서의 권장 설계는 `solo` (`deg >= 2`, `atom_of is None`) 문장을 Negative로 적극 활용한다. 만약 Positive는 항상 `atom_of is not None`(동언어 쌍 존재)이고 Negative의 대다수가 `solo`(동언어 짝 없음)라면, **외부 그래프 정보 없이 텍스트 스타일이나 `deg`/문맥만으로도 `solo` 여부를 구별할 수 있는지** 반증해야 한다!
   - 오라클: (a) 그래프 오라클 `is_atom_member(c)` ($\mathbb{I}[c \in \text{atom\_of}]$) — 만약 `solo` 비율이 `pos`와 극단적으로 다르면 이 오라클이 `0.2018`을 넘길 수 있다! (b) 텍스트 기반 프록시(예: 문장 길이, 구두점 비율, 문자 4-gram 빈도, 허브 수 `deg`).
   - **대응 불변식**: `is_atom_member` 자체를 기존 오라클 바운드 아래로 묶으려면 Negative 중에서도 **일정 비율 이상을 `atoms[iso]`(단, `P`-atom과 분리된 `N`-전용 Atom)에서 충당하거나**, `solo` vs `atom` 문장이 텍스트 특성상 구별 불가능함을 `mv_logreg`로 입증해야 한다.
6. **`mv_logreg` / `mv_gbdt` (다변량 공변량 분류기 오라클)**:
   - 특징 벡터 $\phi(q, c) = [\log(1 + |\text{sid}(c) - \text{sid}(q)|), \; \text{sid}(c) - \text{sid}(q), \; \text{len}(c) - \text{len}(q), \; |\text{len}(c) - \text{len}(q)|, \; \log(1 + \deg(c)), \; \mathbb{I}[\deg(c)=0]]$.
   - `selection`에서 학습하고 `held_out`에서 평가(및 셀 내 5-fold 교차 검증). 1D 마진 균형만 맞추고 2D/3D 결합 상관관계(예: `deg`가 높으면서 `sid`가 가까운 조합)를 방치하는 설계를 반증.
7. **`adv_tie_*` 및 `split_parity_deg` / `split_parity_len` / `split_parity_atom_size`**:
   - `(deg(c), sid(c), tid)`, `(abs(len(c)-len(q)), deg(c), tid)` 등 사전식 결합 정렬 오라클과, `deg`·`len`·Atom 크기에 대한 Two-sample KS 검정 및 `SPLIT_PARITY_MAX` 확장 검정.

---

## 8. 외부 병렬 소스 및 라이선스 요구사항 (RQ5 / RQ6 — 조건부 폴백)

**원칙**: 1단계(알고리즘 개편 + Solo `deg>=2` 센서스)만으로 30개 언어가 모두 채워진다면 외부 소스를 도입하지 않는다(도메인/소스 출처 지름길 원천 차단). 아래 방안은 **센서스 결과 `nob`, `ben`, `kor` 등에서 `deg > deg(pos)` 고유 문장의 물리적 총량 자체가 3,000개 미만으로 판명될 경우에만** 적용하는 조건부 폴백이다.

### 8.1 기검토 소스 감사 및 기존 리포트 간 불일치 해소

기존 4개 리서치 리포트([research-report-k3d1agent.md](file:///D:/OneDrive/Projects/Crow%20Memory/docs/261128_0002_session_universal-language-semantic/research-report-k3d1agent.md), [research-report-mimov26pro.md](file:///D:/OneDrive/Projects/Crow%20Memory/docs/261128_0002_session_universal-language-semantic/research-report-mimov26pro.md), [research-report-glm53flash.md](file:///D:/OneDrive/Projects/Crow%20Memory/docs/261128_0002_session_universal-language-semantic/research-report-glm53flash.md), [research-report-qwen38flash.md](file:///D:/OneDrive/Projects/Crow%20Memory/docs/261128_0002_session_universal-language-semantic/research-report-qwen38flash.md)) 및 [coder-report-u5-supplements-mimov26pro.md](file:///D:/OneDrive/Projects/Crow%20Memory/docs/261128_0002_session_universal-language-semantic/coder-report-u5-supplements-mimov26pro.md) 대조 결과는 다음과 같다:

| 소스 | 구조적 유효성 (Atom/링크 기여) | 라이선스 (텍스트 수준 실사) | 11개 언어 커버리지 및 제약 |
| :--- | :--- | :--- | :--- |
| **Tatoeba 최신 스냅샷 / 확장 링크** | **최고** — 기존 그래프와 동일한 `links.csv` 구조, 100% 인간 작성, `deg`·`sid` 체계 완전 일치 | 주로 **CC-BY 2.0 FR** (일부 CC0). 행별 저자 표기(attribution) 가능 | 30개 언어 전부 지원. 현행 스냅샷 이후 증분된 `nob`, `ben`, `kor`, `yid` 문장·링크 추가 시 **단일 소스 지름길(`src_domain`)이 전혀 생기지 않음** |
| **FLORES-200 / FLORES+** | **유효** — 다국어 병렬(1:1:...:1 N-way)이므로 동일 영어 원문 기준 타 언어 경유 허브 생성 가능. 단, 언어별 문장 2,009개(dev 997 + devtest 1,012) 고정이라 **거대 단일 Atom(size > 64)이 되지 않도록 언어별로 1문장씩만 쓰면 Paraphrase 쌍이 안 됨** | **CC-BY-SA 4.0** (Share-Alike 전파 의무 존재, 상업/재배포 시 생성된 Fixture에도 CC-BY-SA 4.0 및 저작자 표기 적용 결정 필요) | `nob_Latn` 등 다수 포함. 단, `nob`가 **단 27개 Paraphrase 쌍** 부족 문제였을 때는 의미가 있었으나, Lazy Claiming 도입 시 `1,573`쌍으로 이미 400쌍을 충족하므로 Paraphrase 보강 용도로는 불필요 |
| **WikiMatrix** | **유효 (조건부)** — 영어-목표언어 번역 쌍 제공. 단, 위키백과 마이닝 데이터라 **기계 정렬 오류 포함** 및 거대 컴포넌트(`ATOM_MAX=64` 초과) 위험 | **CC-BY-SA 4.0** (위키백과 원문 텍스트 상속) | 인간 직접 번역이 아닌 **자동 추출(mined) 병렬 쌍**이므로 인간 작성(human-authorship) 정책 및 거짓 양성 감사 필수 |
| **HPLT v3** | **무효** — 단일 언어 웹 문서(링크 0개). Atom 증가량 **0** | 패키징 CC0이나 원문은 웹 스크래핑(CommonCrawl/IA 기반, 텍스트별 라이선스 불명확) | **`yid` 완전히 부재** (`404`). 문장 길이 초과로 분할 필요. Brief §9에 의해 재시도 금지 |
| **Samanantar** | 조건부(`hin`, `ben` 한정) | **라이선스 충돌 미해소**: 패키징 표기(CC0) vs HF 카드(`CC-BY-NC-4.0`). **NC 조항 해소 전 사용 금지** (Brief §3.4) | `hin`, `ben`에만 해당. 다른 언어 불가 |
| **AI Hub / 모두의말뭉치 (`kor`)** | 유효 | **제3자 재배포 금지** (오픈소스 재배포 요건 위반) | **사용 불가** |

### 8.2 소스 지름길 방지 및 RQ6(합성 링크) 요건

- **외부 소스 도입 시 필수 균형 규칙**: 외부 소스(`WikiMatrix` 등) 문장은 오직 Negative에만 넣고 Positive는 Tatoeba에서만 뽑으면 `src_membership` 오라클이 즉시 Positive를 100% 식별한다. 따라서 외부 소스를 도입할 경우 **(1) Positive와 Negative 양쪽에 동일한 소스 비율로 혼합**하거나, **(2) `Tatoeba` 최신 스냅샷 증분 + `CC-BY` 다중 번역 데이터만 사용하여 단일 소스 스키마를 유지**해야 한다.
- **RQ6 (합성 링크, Synthetic Links)**:
  - 의미 임베딩 모델로 유사 문장을 엮어 합성 Atom을 만들면, 해당 임베딩 모델과 유사한 아키텍처를 가진 모델이 U6 평가에서 부당하게 유리해지는 **순환성 편향(Circularity Bias)**이 발생한다.
  - 불가피하게 사용할 경우: (a) 평가 대상 후보군과 완전히 독립된 정적 정렬기(예: 어휘/SMT 기반 + 다중 교차 검증)를 동결 버전으로 사용, (b) `provenance`에 `synthetic_link=true` 명시, (c) `synthetic` vs `human-authored` 부분집합 간 모델 순위 역전 여부를 검증하는 **분리 편향 감사(Separate Bias Analysis)**를 게이트에 추가해야 한다.

---

## 9. 트레이드오프, 잔여 실패 모드 및 수학적 비양립성 경계

### 9.1 설계 트레이드오프 및 주의할 실패 모드

1. **`solo` vs `atom_member` 분포 불균형 리스크 (가장 중요한 잔여 리스크)**:
   - 권장 설계에서 `atoms[iso]` 내부 문장 부족을 메우기 위해 `solo`(`deg >= 2`, `atom_of is None`) 문장을 Negative로 대거 사용하면, `pos`는 100% `atom_of is not None`인 반면 `neg`의 상당수가 `atom_of is None`이 된다.
   - 만약 모델이나 오라클이 텍스트 특성(예: `solo` 문장은 주로 영어 1:1 번역용 짧은 관용구이고 `atom` 문장은 다중 번역되는 속담/뉴스 문장인 등)으로 이를 구분한다면 `mv_logreg`나 `solo_vs_atom_indicator`에서 탐지될 수 있다.
   - **완화책**: (a) `atoms[iso]` 중 `P`-전용(200+쌍에 배정된 Atom)을 제외한 **모든 잉여 Atom 멤버들도 Negative 풀에 균등 포함**하고, (b) `solo`와 `atom` 문장 간 길이·차수·어휘 분포 차이를 `mv_logreg`로 검증해야 한다.
2. **4D 이산 쿼터의 구조적 거부율 (Formulation A)**:
   - Formulation A는 `sign`, `sid`, `deg`, `len` 4개 컷이 서로 충돌할 때(`q_sid < pos_sid` 등) 쌍 자체를 거절(`~46.875%` 거절)한다. `nob`처럼 전체 `Paraphrase Pairs`가 `1,573`개(split당 약 786개)인 언어에서는 거절 후 남은 실현 가능 쌍이 split당 약 `417`개($786 \times 0.531$) 수준으로 200개 목표에 근접하게 내려간다.
   - 따라서 `nob` 등에서 4D 이산 컷 거절 후 가용 쌍이 부족할 경우, `sign`과 `sid`의 결합 분포에서 기하학적으로 불가능한 `(sign, sid)` 조합을 무작정 거부하는 대신 **실현 가능한 `(k, m)` 조건부 격자 내에서 균형 분포를 뽑거나 Formulation B(Mahalanobis Min-Cost Flow)로 전환**할 준비를 해야 한다. (단, Brief §9 및 Section 3.1에서 증명했듯 단순 $k+m=15$ 고정은 누수를 유발하므로, **마할라노비스 매칭 + 다변량 오라클 게이트** 조합이 훨씬 안전하다.)
3. **고차수(`deg`) 타이 브레이킹 및 잔여 `adj` 누수**:
   - `build_atoms`는 `universe` 내 모든 `deg <= 512`를 포함하지만, 한 문장이 다른 언어(예: `eng` 외 제3언어)와 연결되어 `adj`로 마킹될 때 `validate_u5.py#L525-536`은 `eng` Star만 검사한다. 다만 R10-02 정신에 따라 확장 연결 요소 내 교차 분할 간선 여부를 사전 분할 단계에서 한 번에 정리하면 잔여 누수도 원천 차단된다.

### 9.2 수학적 비양립성 경계 (Clear Statement of Mathematical Incompatibility)

Brief §12(10)의 요구에 따라 제약 조건이 수학적으로 양립 불가능해지는 정확한 경계를 명시한다:

> **명제 (Physical Supply Floor under 1-Use + `deg` Rank Matching + R10-02)**:
> 현재의 `deg` 순위 매칭(`draw_quotas`의 $g \sim \text{Uniform}\{0,\dots,15\}$)은 `paraphrase` 두 Split(400 케이스, 6,000 Negative)에서 기대값으로 **약 3,000개의 `deg > deg(pos)` (즉 `deg >= 2`)인 Negative**를 요구한다. (단, `deg(pos) >= 1`이고 `== deg(pos)` 동률은 제외되므로 실질적으로 `deg >= 2` 또는 `deg(pos)`보다 큰 차수가 필요함).
> 만약 **1-use-per-sentence(`f_cell == 1`)** 와 **R10-02 Split 분리**를 동시에 유지한다면, 어떤 언어 $L$에서 `(Query + Positive + Probe로 소비된 문장)`을 제외하고 **물리적으로 남아있는 `deg >= 2` (및 각 `pos` 차수 초과) 고유 문장(Atom 멤버 + Solo 문장 합산)의 총수가 3,000개(여유분 포함 약 3,500개) 미만일 경우, 외부 병렬 소스 추가 없이는 100% 수학적으로 해가 존재하지 않는다(Infeasible).**

이 경계는 알고리즘(Dinic Flow, Min-Cost Flow)으로 절대 넘을 수 없는 **비둘기집 원리(Pigeonhole Principle)**의 한계이다. 따라서 다음 절의 1단계 센서스 스크립트로 11개 언어의 `solo_deg2+`와 `atom_deg2+` 실측 총량을 확인하는 것이 모든 작업의 최우선 순위이다.

---

## 10. 구현 가능한 Python 의사코드 & 권장 실험 순서

### 10.1 실행 가능한 Python 의사코드 (Sensor Census + Stratified Split + Lazy Dinic Flow)

아래 코드는 Python 표준 라이브러리(`collections`, `array`, `hashlib`)만으로 동작하며, 기존 `build_u5_corpus.py`의 핵심 데이터 구조(`atoms`, `atom_of`, `neg_order`, `pool_deg_pre`, `Claims`)에 직접 이식할 수 있는 수준으로 작성되었다.

```python
from collections import defaultdict, deque
from array import array
import hashlib

# ---------------------------------------------------------------------------
# 1. Step A: Exact Deg-Stratified Supply Census (11개 언어 물리적 한계 판정용)
# ---------------------------------------------------------------------------
def run_supply_census(iso, atoms, atom_of, neg_order, deg, para_pairs, cross_pairs):
    """Count exact non-singleton supply separated by atom membership vs solo."""
    atom_sids_deg2 = 0
    solo_sids_deg2 = 0
    solo_sids_deg1 = 0
    zero_deg_sids = 0
    for sid in neg_order[iso]:
        d = deg.get(sid, 0)
        in_atom = sid in atom_of[iso]
        if d == 0:
            zero_deg_sids += 1
        elif in_atom and d >= 2:
            atom_sids_deg2 += 1
        elif not in_atom and d >= 2:
            solo_sids_deg2 += 1
        elif not in_atom and d == 1:
            solo_sids_deg1 += 1

    # Paraphrase Q/Pos consumes ~800 sids, Cross Q consumes ~400 sids, Probe ~50 sids
    # Note: Cross Q and Para Q/Pos mostly draw from deg >= 1 pool.
    total_deg2_plus = atom_sids_deg2 + solo_sids_deg2
    return {
        "iso": iso,
        "atoms": len(atoms[iso]),
        "para_pairs": len(para_pairs),
        "cross_pairs": len(cross_pairs),
        "atom_sids_deg2+": atom_sids_deg2,
        "solo_sids_deg2+": solo_sids_deg2,
        "solo_sids_deg1": solo_sids_deg1,
        "zero_deg_sids": zero_deg_sids,
        "total_deg2+": total_deg2_plus,
        # Rough conservative safety threshold: 3,000 deg>deg(pos) negs + ~1,200 Q/Pos overlap
        "likely_feasible_without_external": total_deg2_plus >= 3600 and len(para_pairs) >= 450,
    }


# ---------------------------------------------------------------------------
# 2. Step B: Stratified 50/50 Pre-Partitioning (R10-02 Compliant)
# ---------------------------------------------------------------------------
def hkey_int(salt, key_str):
    return int.from_bytes(hashlib.blake2b(f"{salt}|{key_str}".encode(), digest_size=8).digest(), "big")

def stratified_pre_partition(iso, atoms, atom_of, neg_order, deg, adj, lang_of):
    """
    Partition connected components (atoms + eng-star bridges) and solo sids
    50/50 into 'selection' and 'held_out' (after reserving 5% for 'probe').
    """
    # Group units: each bounded atom (plus any solo sid) gets a deterministic stratification key
    units = []  # (stratum_key, unit_type, unit_id, members)
    for key, info in atoms[iso].items():
        mems = info["members"]
        max_d = max(deg.get(m, 0) for m in mems)
        med_sid = mems[len(mems) // 2]
        # Stratum bucket: (size_bin, deg_bin, sid_hash_tie)
        units.append(((len(mems), min(max_d, 16), med_sid // 10000, hkey_int("part", key)),
                      "atom", key, mems))

    for sid in neg_order[iso]:
        if sid not in atom_of[iso]:
            d = deg.get(sid, 0)
            units.append(((1, min(d, 16), sid // 10000, hkey_int("part_solo", str(sid))),
                          "solo", sid, [sid]))

    units.sort(key=lambda x: x[0])

    split_of_atom = {}
    split_of_solo = {}
    # Deterministic ABBA / Probe assignment
    for idx, (_, utype, uid, _mems) in enumerate(units):
        if idx % 20 == 19:
            sp = "probe"
        elif (idx % 4) in (0, 3):
            sp = "selection"
        else:
            sp = "held_out"
        if utype == "atom":
            split_of_atom[uid] = sp
        else:
            split_of_solo[uid] = sp
    return split_of_atom, split_of_solo


# ---------------------------------------------------------------------------
# 3. Step C: Pure-Stdlib Dinic Unit Flow for Cell-Wide 4D Quota Matching
# ---------------------------------------------------------------------------
class DinicCSR:
    """Memory-lean Dinic Max-Flow using Python stdlib array('i') and deque."""
    def __init__(self, n_nodes):
        self.n = n_nodes
        self.head = array('i', [-1]) * n_nodes
        self.to = array('i')
        self.cap = array('i')
        self.nxt = array('i')

    def add_edge(self, u, v, c):
        self.to.append(v); self.cap.append(c); self.nxt.append(self.head[u])
        self.head[u] = len(self.to) - 1
        self.to.append(u); self.cap.append(0); self.nxt.append(self.head[v])
        self.head[v] = len(self.to) - 1

    def max_flow(self, s, t):
        flow = 0
        level = array('i', [-1]) * self.n
        it = array('i', [0]) * self.n
        while True:
            for i in range(self.n):
                level[i] = -1
            level[s] = 0
            q = deque([s])
            while q:
                u = q.popleft()
                e = self.head[u]
                while e != -1:
                    if self.cap[e] > 0:
                        v = self.to[e]
                        if level[v] < 0:
                            level[v] = level[u] + 1
                            if v == t:
                                break
                            q.append(v)
                    e = self.nxt[e]
            if level[t] < 0:
                break
            for i in range(self.n):
                it[i] = self.head[i]

            def dfs(u, pushed):
                if pushed == 0 or u == t:
                    return pushed
                e = it[u]
                while e != -1:
                    it[u] = e
                    if self.cap[e] > 0:
                        v = self.to[e]
                        if level[v] == level[u] + 1:
                            tr = dfs(v, min(pushed, self.cap[e]))
                            if tr > 0:
                                self.cap[e] -= tr
                                self.cap[e ^ 1] += tr
                                return tr
                    e = self.nxt[e]
                return 0

            while True:
                pushed = dfs(s, 10**9)
                if pushed == 0:
                    break
                flow += pushed
        return flow


def solve_cell_matching(cases_with_orthants, cand_limit_per_orthant=20):
    """
    cases_with_orthants: list of dicts for 200 accepted cases:
      {
        "case_id": int,
        "orthant_demands": {orth_id: x_ic},         # sum == 15
        "orthant_cands": {orth_id: [norm_idx, ...]}  # disjoint across orthants for a case
      }
    Returns dict {case_id: [norm_idx, ...]} if total flow == 200 * 15 == 3000, else None.
    """
    active_nodes = []  # (case_idx, orth_id, demand, cands)
    norm_to_node = {}
    for c_idx, case in enumerate(cases_with_orthants):
        for orth_id, dem in case["orthant_demands"].items():
            if dem > 0:
                cands = case["orthant_cands"][orth_id][:cand_limit_per_orthant]
                if len(cands) < dem:
                    return None
                active_nodes.append((c_idx, orth_id, dem, cands))
                for n_idx in cands:
                    if n_idx not in norm_to_node:
                        norm_to_node[n_idx] = -1

    n_act = len(active_nodes)
    n_norm = len(norm_to_node)
    S, T = 0, 1 + n_act + n_norm
    for idx, n_key in enumerate(norm_to_node.keys()):
        norm_to_node[n_key] = 1 + n_act + idx
    node_to_norm = {v: k for k, v in norm_to_node.items()}

    dinic = DinicCSR(T + 1)
    edge_records = []  # (case_idx, norm_idx, forward_edge_id)

    for a_i, (c_idx, _orth_id, dem, cands) in enumerate(active_nodes):
        u = 1 + a_i
        dinic.add_edge(S, u, dem)
        for n_idx in cands:
            v = norm_to_node[n_idx]
            fwd_eid = len(dinic.to)  # edge index before add_edge
            dinic.add_edge(u, v, 1)
            edge_records.append((c_idx, n_idx, fwd_eid))

    for v in norm_to_node.values():
        dinic.add_edge(v, T, 1)

    target_flow = len(cases_with_orthants) * 15
    if dinic.max_flow(S, T) != target_flow:
        return None

    assigned = defaultdict(list)
    for c_idx, n_idx, fwd_eid in edge_records:
        # Saturated forward edge has remaining cap == 0
        if dinic.cap[fwd_eid] == 0:
            assigned[c_idx].append(n_idx)
    return assigned
```

### 10.2 권장 실험 및 검증 순서 (Brief §8 정합 실행 계획)

1. **현행 v4/v5 상태 동결**: 기존 배포된 v4 Fixture를 덮어쓰지 않도록 별도 실험 브랜치/디렉토리에서 작업한다.
2. **Step 1 — `deg`-계층별 Solo vs Atom 정밀 센서스 실행**:
   - 위 `run_supply_census` 로직을 30개 언어 전체(특히 11개 차단 언어: `yid`, `cmn`, `ara`, `vie`, `bul`, `ron`, `hin`, `ind`, `kor`, `ben`, `nob`)에 대해 실행하여, **`atom_sids_deg2+` 및 `solo_sids_deg2+` 실측치**를 확보한다.
   - 만약 `nob`/`ben`/`kor` 중 어느 하나라도 `total_deg2+`가 물리적 하한(3,000개 + Q/Pos 점유분)에 미달하면 즉시 7단계(외부 병렬 소스)로 직행하고, 충족한다면 외부 소스 없이 3단계로 진행한다.
3. **Step 2 — Stratified 50/50 Pre-Partitioning + Lazy Claiming + Dinic Unit Flow 프로토타입**:
   - `build_u5_corpus.py`의 실험 사본에 4대 수정 사항(사전 계층화 양분, 무잠금 Phase 1, `AliveIndex` 동기화, `DinicCSR` 매칭)을 구현한다.
   - (참고: 만약 `nob` 등 4D 쿼터의 `46.875%` 거절률 때문에 `para_pairs` 400쌍 선별 자체가 빡빡하다면, Formulation B인 **Mahalanobis Min-Cost Flow**로 전환하여 거절률 0% 상태에서 공변량 균형을 맞춘다.)
4. **Step 3 — 30개 전 언어 200/200 채우기 측정 및 오라클 검증**:
   - 30 $\times$ 4 $\times$ 200 = 24,000 케이스 생성 여부를 확인한다.
   - `validate_u5.py`(R8-01, R8-10, R10-02) + 기존 `oracle_gauntlet.py` + **Section 7의 신규 7종 적대적 오라클(`solo_vs_atom_indicator`, `mv_logreg`, `freq_asc`, `xsplit_atom_excl`, `xcase_q_atom`, `adv_tie_*`, `split_parity_*`)**을 전수 실행한다.
5. **Step 4 — 조건부 외부 병렬 소스 보강 (Step 1에서 물리적 공급 부족이 확인된 언어에 한함)**:
   - 가장 우선순위가 높은 것은 **단일 소스 지름길(`src_membership`)이 발생하지 않는 최신 Tatoeba 스냅샷 증분**이며, 부족 시 CC-BY-SA 4.0 전파 결정 하에 WikiMatrix/FLORES+를 Positive·Negative 양쪽에 동률 혼합하여 투입한다.
6. **Step 5 — 최종 동결 및 U6 재평가**:
   - 모든 해시와 provenance(행별 출처·저자·라이선스)를 재동결하고, `validate_u5.py`, 전체 `oracle_gauntlet.py`, `pytest`, 네이티브 테스트를 통과한 뒤 기존 U6 모델 측정치를 전면 무효화 및 재측정한다.
