# Brain-Inspired Neural Memory Architectures for Local-First AI Coding Assistants (2023–2026 Research Dossier)

> **Scope**: External scientific & engineering evaluation of 5 genuinely distinct, brain-inspired neural memory paradigms (plus the local CPU neural encoding layer) for **Crow Memory** — a local-first Python + SQLite external synaptic memory system serving short-lived CLI hooks (`SessionStart`, `UserPromptSubmit`, `PostToolUse`) and/or a lightweight local sidecar/MCP process on consumer CPUs.

---

## Executive Comparison Matrix

| Paradigm | Brain Mechanism | Core Mathematical Engine | CPU Recall Latency (10k items) | RAM Footprint | Short-Lived CLI Hook Viability | Explainability & Hallucination Risk | Primary Failure Mode |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **1. Sparse Modern Hopfield + Hebbian / Oja / STDP** | CA3 auto-associative attractor dynamics & activity-dependent synaptic plasticity | Energy minimization $E(\xi)$ with $\alpha$-entmax / sparsemax retrieval + Oja-normalized Hebbian / STDP weight updates | **1–5 ms** (NumPy BLAS) | **15–40 MB** | **High** (pure NumPy + SQLite BLOBs; <50 ms cold start) | **High** (retrieves exact stored patterns or sparse convex combinations; zero generative hallucination) | Spurious minima / metastable mixing (dense softmax); Hebbian weight runaway |
| **2. Test-Time Neural Memory (Titans / MIRAS / TTT / Gated DeltaNet)** | Dopaminergic surprise-gated consolidation, eligibility traces (momentum), active forgetting | Online test-time gradient descent on a tiny MLP/matrix state: $S_t = \eta_t S_{t-1} - \theta_t \nabla \ell$, $M_t = (1-\alpha_t)M_{t-1} + S_t$ | **0.5–3 ms** (micro-MLP forward/step) | **10–30 MB** (micro-MLP weights <1 MB) | **High** (if micro-MLP is in NumPy/ONNX), **Low** (if PyTorch) | **Low** (opaque distributed weights; cannot decode verbatim code/text without an external store) | Catastrophic forgetting; inability to recall exact literals (CLI flags, file paths) |
| **3. Complementary Learning Systems (CLS: HippoRAG 2 / Larimar)** | Hippocampal fast episodic indexing (DG–CA3–CA1) + Neocortical slow semantic consolidation (sleep/replay) | Dual-store: Fast episodic index (sparse KG / matrix) + Personalized PageRank (PPR) + offline replay consolidation | **5–25 ms** (sparse PPR / matrix read) | **30–80 MB** (graph + sparse vectors) | **Medium-High** for read; **Low** for synchronous LLM-based OpenIE write (must defer writes to offline "sleep") | **Very High** (traceable multi-hop paths & source episodes) | Hub hairball in graph; high latency/cost if LLM extraction runs on hot hook path |
| **4. Sparse Distributed Memory (Kanerva SDM) & HDC / VSA** | Cerebellar/cortical high-dimensional distributed representations & symbolic binding | $D \in [4096, 10000]$ binary/bipolar hypervectors with Binding ($\otimes$), Bundling ($\oplus$), Permutation ($\rho$), Hamming / POPCNT | **< 1 ms** (packed `uint64` XOR + POPCNT) | **15–25 MB** (1.25 KB / memory at $D=10\text{k}$) | **Very High** (pure NumPy/C-bitops; <20 ms cold start; zero DL runtime) | **High** (algebraic unbinding of `role ⊗ filler` composites; deterministic) | Superposition crosstalk beyond capacity ($\approx 0.1D$ items/bundle); lacks innate lexical synonymy without encoder |
| **5. Neural Synaptic Graph (SYNAPSE / ACT-R Spreading Activation + LIF / CfC)** | Leaky Integrate-and-Fire (LIF) membrane dynamics, lateral inhibition, Fan Effect, continuous-time decay | Multi-hop energy propagation over Episodic-Semantic Graph with degree dilution (Fan Effect), k-WTA lateral inhibition, & CfC closed-form time-constants | **2–10 ms** (2–3 hop sparse matvec) | **20–50 MB** | **High** (pure NumPy/SQLite; CfC cell <1 ms on CPU) | **Very High** (explicit activation traces across temporal, semantic, and causal edges) | Runaway hub activation without Fan Effect / inhibition; threshold hyperparameter sensitivity |

---

## Paradigm 1: Modern Hopfield Networks (Continuous & Sparse Associative Memory) + Hebbian Plasticity / Oja's Rule / STDP

### 1.1 Neuroscience & Mathematical Mechanism
Classical Hopfield networks (1982) modeled hippocampal CA3 recurrent collaterals as binary energy-minimizing attractor networks, but suffered from a tiny linear storage capacity ($\approx 0.14d$). **Modern Hopfield Networks** (Ramsauer et al., 2020/2021, `arXiv:2008.02217`) lifted this to continuous states with **exponential storage capacity** relative to dimension $d$, via the Lyapunov energy function:

$$E(\xi) = -\text{lse}(\beta, X^T \xi) + \frac{1}{2}\xi^T\xi + \text{const}, \quad \text{lse}(\beta, z) = \beta^{-1}\log\sum_{i=1}^N \exp(\beta z_i)$$

Minimizing $E(\xi)$ via concave-convex procedure yields a **single-step pattern completion update** that is mathematically equivalent to Transformer softmax attention:

$$\xi^{\text{new}} = X \,\text{softmax}(\beta X^T \xi)$$

where $X \in \mathbb{R}^{d \times N}$ is the matrix of stored memory patterns, $\xi \in \mathbb{R}^d$ is the noisy/partial query cue, and $\beta > 0$ is the inverse temperature controlling attractor sharpness.

- **Universal Hopfield Networks** (Millidge et al., ICML 2022) generalized all single-shot associative memories into a three-stage pipeline: **Similarity** ($s(X, \xi)$) $\to$ **Separation** ($f(\beta s)$) $\to$ **Projection** ($P \cdot f$).
- **Sparse Modern Hopfield Networks** (Hu et al., NeurIPS 2023, `arXiv:2309.12673`) and **Sparse & Structured Hopfield Networks** (Blondel, Martins et al., 2024, `arXiv:2402.13725`) replaced softmax with Fenchel-Young / Tsallis $\alpha$-entmax (e.g., `sparsemax`, $\alpha=2$). Unlike dense softmax—which always assigns non-zero weight to every stored memory—sparse Hopfield networks assign **exact zero probability** to irrelevant memories, achieving tighter retrieval error bounds and provably converging to exact single stored attractors without metastable blending.
- **Synaptic Plasticity (Hebbian / Oja / STDP)**: While Hopfield retrieval performs *pattern completion*, the associative weights $W$ between co-recalled or co-occurring memories evolve biologically:
  - **Oja's Rule** (stabilized Hebbian learning): $\Delta w_i = \eta y (x_i - y w_i)$, where the $-y^2 w_i$ homeostatic decay term constrains $\|w\|_2 \to 1$, preventing unbounded weight explosion while extracting principal directions.
  - **Spike-Timing-Dependent Plasticity (STDP)**: Asymmetric causal weight updates based on temporal offset $\Delta t = t_{\text{post}} - t_{\text{pre}}$ between two events (e.g., *error/symptom* followed within minutes by *successful fix/build exit 0* $\implies$ strong forward causal potentiation $A_+ e^{-\Delta t / \tau_+}$, while reverse order triggers depression $-A_- e^{\Delta t / \tau_-}$).

### 1.2 Real-World CPU Footprint (CLI Hook vs. Sidecar)
- **Compute**: A single sparse Hopfield retrieval over $N = 10,000$ memories of dimension $d = 256$ (or $384$) is one `float32` GEMV ($10000 \times 256 \approx 2.56\text{M}$ FLOPs) + sparsemax sort ($\mathcal{O}(N \log N)$ or top-$k$ partial sort). In NumPy (OpenBLAS/MKL), this executes in **1–5 ms** on a consumer laptop CPU.
- **RAM & Storage**: $10,000 \times 256 \times 4\text{ bytes} \approx \mathbf{10.2\text{ MB}}$ (`float32`), or **2.5 MB** (`int8` quantized). Easily stored as raw `BLOB`s in SQLite and loaded/mmap'd in <10 ms.
- **Dependencies**: Pure `numpy` + `sqlite3` (zero PyTorch/TensorFlow required for the Hopfield/Hebbian engine itself). Cold start in a CLI hook is **~40–60 ms** (dominated by Python + NumPy import).

### 1.3 Failure Modes & Mitigations
1. **Metastable States / Spurious Minima**: With dense softmax and moderate $\beta$, a query equidistant between two distinct coding bugs converges to an average vector that matches neither. *Mitigation*: Use **$\alpha$-entmax / sparsemax** (Hu et al., 2023; Blondel et al., 2024) and adaptive $\beta$ scaling by query norm/entropy; run 2–3 attractor iterations with energy monitoring ($E(\xi^{t+1}) < E(\xi^t)$).
2. **Hebbian Runaway & Hub Collapse**: Naive $\Delta W = \eta x_i x_j$ causes frequently recalled memories (e.g., general style rules) to dominate all queries. *Mitigation*: Enforce **Oja's normalization** or synaptic homeostatic scaling ($\sum_j W_{ij} = \text{const}$) plus polarity-modulated STDP.
3. **Encoding Bottleneck**: Hopfield dynamics operate on continuous vectors, so retrieval quality is upper-bounded by the local text-to-vector encoder (see Section 6).

### 1.4 Authoritative References
- Ramsauer, H., et al. (2020/2021). *Hopfield Networks is All You Need*. ICLR 2021. `arXiv:2008.02217` — https://arxiv.org/abs/2008.02217
- Millidge, B., Salvatori, T., Song, Y., Lukasiewicz, T., & Bogacz, R. (2022). *Universal Hopfield Networks: A General Framework for Single-Shot Associative Memory Models*. ICML 2022. https://proceedings.mlr.press/v162/millidge22a.html
- Hu, J. Y.-C., Yang, D., Wu, D., Xu, C., Chen, B.-Y., & Liu, H. (2023). *On Sparse Modern Hopfield Model*. NeurIPS 2023. `arXiv:2309.12673` — https://arxiv.org/abs/2309.12673
- Santos, S., Niculae, V., McNamee, D. C., & Martins, A. F. T. (2024). *Sparse and Structured Hopfield Networks*. ICML 2024. `arXiv:2402.13725` — https://arxiv.org/abs/2402.13725

---

## Paradigm 2: Test-Time Neural Memory — Titans (DeepMind 2025) / MIRAS / Test-Time Training (TTT) / Fast Weight Programmers

### 2.1 Neuroscience & Mathematical Mechanism
Instead of storing memories passively in a growing table, **Test-Time Neural Memory** treats memory itself as a **plastic neural network whose weights update online during inference**—mirroring how biological synapses encode experience via prediction-error-driven plasticity (dopaminergic surprise signals), synaptic eligibility traces (momentum), and active synaptic forgetting (weight decay).

- **Fast Weight Programmers (FWP)** & **DeltaNet** (Schlag, Irie & Schmidhuber, ICML 2021; Yang et al., 2024): Showed that linear attention is equivalent to a fast-weight outer-product memory $M_t = M_{t-1} + v_t k_t^T$, which suffers from interference. Adding the **Delta Rule** ($M_t = M_{t-1} + \beta_t (v_t - M_{t-1} k_t) k_t^T$) lets the memory actively *erase and overwrite* stale associations for key $k_t$.
- **Test-Time Training (TTT)** (Sun et al., 2024, `arXiv:2407.04620`): Generalized the recurrent hidden state into an explicit sub-model $f(x; W_t)$ (linear or 2-layer MLP) updated at inference time via self-supervised gradient descent: $W_t = W_{t-1} - \eta \nabla \ell(W_{t-1}; x_t)$.
- **Titans** (Behrouz, Zhong & Mirrokni, Google Research, Dec 2024 / 2025, `arXiv:2501.00663`) & **MIRAS** (`arXiv:2504.13173`, Apr 2025): Unified associative memory, attentional bias, retention regularization, and online optimization into a deep **Neural Long-Term Memory (LMM)** with three biologically grounded controls:
  1. **Momentary Surprise** ($-\theta_t \nabla \ell(M_{t-1}; k_t, v_t)$): High prediction error (unexpected bug, novel architectural constraint) triggers large weight updates; redundant/predictable events produce near-zero gradients and are ignored.
  2. **Past Surprise / Momentum** ($S_t$): Smooths transient spikes so contextually related follow-up events are consolidated together:
     $$S_t = \eta_t S_{t-1} - \theta_t \nabla \ell(M_{t-1}; k_t, v_t)$$
  3. **Adaptive Forgetting Gate / Retention Regularization** ($\alpha_t \in [0, 1]$): Prevents capacity overflow by decaying stale weights when context shifts:
     $$M_t = (1 - \alpha_t) M_{t-1} + S_t$$
  Titans pairs this LMM with attention in three topologies—most relevant to external agent memory is **MAC (Memory as Context)**, where LMM outputs a learned memory readout prepended to the LLM's context.

### 2.2 Real-World CPU Footprint (CLI Hook vs. Sidecar)
- **Compute**: A standalone 2-layer micro-MLP memory ($d_{\text{in}}=256 \to h=256 \to d_{\text{out}}=256$, $\approx 131\text{K}$ parameters) implemented in pure NumPy performs a forward pass + single-step analytical backprop (surprise gradient + momentum + weight decay) in **0.5–3 ms on CPU**.
- **RAM & Storage**: Weight matrices $M_t$ + momentum buffer $S_t$ occupy **~1.05 MB total** (`float32`), serializable as a single SQLite `BLOB` per project/domain.
- **Dependencies**: Pure `numpy` (no PyTorch autograd needed for a 2-layer MLP with analytical gradients!).
- **Crucial Architectural Constraint for Coding Assistants**: A 131K-parameter neural weight matrix **cannot store or decode verbatim strings** (e.g., exact error codes, file paths, CLI flags). In a real-world external memory like Crow Memory, a Titans/MIRAS micro-MLP should be used as:
  1. A **Surprise & Salience Gate** (deciding *whether* a `PostToolUse` event or conversation turn is surprising enough to persist, preventing notepad bloat), and/or
  2. A **Continuous Latent Preference / Routing Memory** that maps `(query_vec, project_vec)` $\to$ `(expected_register_weights, expected_polarity, transformed_retrieval_cue)` to bias downstream retrieval (the **MAC** pattern).

### 2.3 Failure Modes & Mitigations
1. **Catastrophic Forgetting**: Rapid sequential updates on one debugging session overwrite earlier architectural preferences. *Mitigation*: Adaptive forgetting gate $\alpha_t$ bounded away from 1, plus **experience replay** (interleaving gradients from high-salience stored episodes during idle consolidation).
2. **Opacity & Hallucination Risk**: Purely parametric neural weights cannot be audited by the user (`crow admin inspect`) and can confabulate values. *Mitigation*: Never decode raw text from LMM weights; pair LMM with a lossless episodic SQLite store (hybrid parametric-nonparametric memory).
3. **Cold Start & Meta-Parameter Sensitivity**: Learning rate $\theta_t$, momentum $\eta_t$, and decay $\alpha_t$ require careful calibration (or meta-learning) to avoid divergence on noisy CLI hook streams. *Mitigation*: Gradient norm clipping + bounded Huber/$\ell_2$ associative loss (as formalized in MIRAS's *Yaad* model).

### 2.4 Authoritative References
- Behrouz, A., Zhong, P., & Mirrokni, V. (2025). *Titans: Learning to Memorize at Test Time*. Google Research. `arXiv:2501.00663` — https://arxiv.org/abs/2501.00663
- Behrouz, A., Razaviyayn, M., Zhong, P., & Mirrokni, V. (2025). *It's All Connected: A Journey Through Test-Time Memorization, Attentional Bias, Retention, and Online Optimization (MIRAS)*. `arXiv:2504.13173` — https://arxiv.org/abs/2504.13173
- Sun, Y., Li, X., Dalal, K., et al. (2024). *Learning to (Learn at Test Time): RNNs with Expressive Hidden States (TTT)*. `arXiv:2407.04620` — https://arxiv.org/abs/2407.04620
- Schlag, I., Irie, K., & Schmidhuber, J. (2021). *Linear Transformers Are Secretly Fast Weight Programmers*. ICML 2021. https://proceedings.mlr.press/v139/schlag21a.html
- Yang, S., Wang, B., Zhang, Y., Shen, Y., & Kim, Y. (2024). *Parallelizing Linear Transformers with the Delta Rule over Sequence Length (DeltaNet)*. NeurIPS 2024. `arXiv:2406.06484` — https://arxiv.org/abs/2406.06484

---

## Paradigm 3: Complementary Learning Systems (CLS) — Hippocampal Fast Episodic Indexing + Neocortical Slow Semantic Consolidation

### 3.1 Neuroscience & Mathematical Mechanism
**Complementary Learning Systems (CLS) Theory** (McClelland, McNaughton & O'Reilly, 1995; Kumaran, Hassabis & McClelland, 2016) explains how the mammalian brain avoids the **stability–plasticity dilemma** via two coupled subsystems:
1. **Hippocampus (Fast, Sparse, Episodic)**:
   - **Dentate Gyrus (DG)** performs *pattern separation*—projecting overlapping inputs into high-dimensional sparse codes so similar coding bugs don't collide.
   - **CA3** performs *auto-associative pattern completion*—linking co-occurring entities/files/errors into a relational index.
   - **CA1** performs *mismatch detection* (novelty/comparator).
2. **Neocortex (Slow, Distributed, Semantic)**: Gradually absorbs statistical regularities, generalized rules, and user preferences via **offline sleep/replay consolidation** (hippocampal sharp-wave ripples replaying episodic traces into cortical summaries while pruning redundant raw traces).

Recent 2024–2025 LLM memory instantiations prove this works at scale:
- **HippoRAG** (Gutiérrez et al., Ohio State Univ., NeurIPS 2024, `arXiv:2405.14831`) & **HippoRAG 2** (ICML 2025, `arXiv:2502.14802`): Models the hippocampus as a schemaless **Knowledge Graph index** paired with dense embeddings (parahippocampal region) and **Personalized PageRank (PPR)** for single-step multi-hop associative recall:
  $$\pi = (1 - \gamma) s + \gamma P^T \pi$$
  where $s$ is the query-seeded teleportation vector and $P$ is the transition matrix. Crucially, **HippoRAG 2** solved the single-hop factual accuracy drop of early Graph-RAG by integrating both **phrase/entity nodes and full passage nodes** into the same PPR graph with contextual recognition memory.
- **Larimar** (Das, Chaudhury, Nelson, Melnyk et al., IBM Research & Princeton, ICML 2024, `arXiv:2403.11901`, `github.com/IBM/larimar`): Implements a fast, one-shot **distributed episodic memory matrix** $M \in \mathbb{R}^{K \times d}$ inspired by Kanerva Machine / CLS. Writing a new episode solves a closed-form linear update (pseudoinverse / Bayesian update) in one shot without gradient descent, supporting **selective forgetting (erasure)** and 4–10× faster knowledge editing than gradient-based editors.

### 3.2 Real-World CPU Footprint (CLI Hook vs. Sidecar)
- **Read Path (PPR / Larimar Read)**: Sparse Personalized PageRank (power iteration, 10–15 iterations) over 10,000–50,000 nodes in `scipy.sparse` or pure NumPy CSR takes **5–25 ms on CPU**, **30–80 MB RAM**, stored natively in SQLite `nodes` / `edges` tables.
- **Write Path Bottleneck**: HippoRAG's *OpenIE* triple extraction calls an LLM per document—**unusable synchronously inside a <100 ms CLI hook** (`PostToolUse`).
- **Local-First Adaptation ("Awake vs. Sleep" Split)**:
  - *Awake (CLI Hook, <20 ms)*: Fast non-LLM episodic capture into the Hippocampal store (sparse lexical/AST entities + dense vector + polarity/exit code).
  - *Sleep (Idle / Session-End / Background Consolidation)*: Periodic replay merges repeated episodic patterns into Neocortical semantic rules (`arch`/`style` registers), updates graph synonymy edges, and prunes/decays low-salience redundant episodes.

### 3.3 Failure Modes & Mitigations
1. **Graph Hub Dominance ("Hairball")**: Common tokens/entities (`python`, `sqlite`, `git`) accumulate thousands of edges and hijack PPR mass. *Mitigation*: Inverse-degree specificity weighting (IDF-like node dampening) and synonymy threshold gating ($\cos > 0.8$).
2. **Synchronous Extraction Latency**: Running LLM OpenIE on every hook breaks CLI responsiveness. *Mitigation*: Strict CLS separation—fast zero-LLM episodic write during active coding; deferred consolidation at session end or idle daemon tick.
3. **Pure Graph Factual Regression**: Entity-only graphs lose verbatim context. *Mitigation*: Follow **HippoRAG 2** by including raw episode/passage nodes directly in the PPR graph alongside extracted concepts.

### 3.4 Authoritative References
- Gutiérrez, B. J., Shu, Y., Gu, Y., Yasunaga, M., & Su, Y. (2024). *HippoRAG: Neurobiologically Inspired Long-Term Memory for Large Language Models*. NeurIPS 2024. `arXiv:2405.14831` — https://arxiv.org/abs/2405.14831
- Gutiérrez, B. J., Shu, Y., Qi, W., Zhou, S., & Su, Y. (2025). *From RAG to Memory: Non-Parametric Continual Learning for Large Language Models (HippoRAG 2)*. ICML 2025. `arXiv:2502.14802` — https://arxiv.org/abs/2502.14802 | Repo: https://github.com/OSU-NLP-Group/HippoRAG
- Das, P., Chaudhury, S., Nelson, E., Melnyk, I., et al. (2024). *Larimar: Large Language Models with Episodic Memory Control*. ICML 2024. `arXiv:2403.11901` — https://arxiv.org/abs/2403.11901 | Repo: https://github.com/IBM/larimar

---

## Paradigm 4: Sparse Distributed Memory (Kanerva SDM) & Hyperdimensional Computing (HDC) / Vector Symbolic Architectures (VSA)

### 4.1 Neuroscience & Mathematical Mechanism
Inspired by Pentti Kanerva's **Sparse Distributed Memory** (1988)—originally modeled on the cerebellar cortex's massive granule-cell expansion—and formalized in **Hyperdimensional Computing (HDC) / Vector Symbolic Architectures (VSA)** (Kleyko et al., *ACM Computing Surveys* 2022–2023), information is encoded as **ultra-high-dimensional holographic vectors** ($D \approx 4,096\text{–}10,000$ dimensions, binary $\{0, 1\}^D$ or bipolar $\{-1, +1\}^D$).

- **Theoretical Bridge to Modern AI**: Bricken & Pehlevan (NeurIPS 2021, *Attention Approximates Sparse Distributed Memory*) proved mathematically that Transformer softmax attention closely approximates a hyperspherical variant of Kanerva's SDM, where hard memory locations are activated within a Hamming/cosine radius $r$ of the query.
- **Three Brain-Like Algebraic Operations** (enabling *compositional symbolic reasoning* in flat vector space, impossible with plain cosine RAG):
  1. **Binding ($\otimes$)**: Elementwise XOR (binary) or multiply (bipolar) creates a quasi-orthogonal composite key-value pair:
     $$v_{\text{episode}} = (\text{ROLE}_{\text{reg}} \otimes \text{bug}) \oplus (\text{ROLE}_{\text{proj}} \otimes \text{crow}) \oplus (\text{ROLE}_{\text{err}} \otimes \text{sqlite\_lock})$$
  2. **Bundling ($\oplus$)**: Elementwise addition + majority-vote thresholding superposes multiple facts into a single fixed-size trace without growing dimensionality.
  3. **Permutation ($\rho$)**: Cyclic bit-shift encodes temporal/causal sequence order ($\rho^0(A) \oplus \rho^1(B) \oplus \rho^2(C)$).
  4. **Unbinding (Recall)**: Because XOR/bipolar multiplication is self-inverse, querying `v_episode ⊗ ROLE_err` directly recovers a noisy version of `sqlite_lock`, which a clean-up associative memory snaps to the exact stored symbol!

### 4.2 Real-World CPU Footprint (CLI Hook vs. Sidecar)
- **Compute**: A $D = 10,000$-bit binary hypervector packs into **157 `uint64` integers (1.25 KB)**. Computing exact Hamming distance against **10,000 stored memories** is $1.57\text{M}$ XOR + hardware `POPCNT` operations—executing in **< 1 ms on a consumer CPU** in NumPy (via `np.bitwise_xor` + `np.bitwise_count`, native in NumPy 2.0) or Rust/Cython.
- **RAM & Storage**: 10,000 binary hypervectors = **12.5 MB total**.
- **Dependencies**: Pure `numpy` (or `torchhd` if PyTorch is already present, though unnecessary for CPU bitwise VSA). **Cold start < 20–40 ms**, making it the **single fastest paradigm for short-lived CLI hooks**.

### 4.3 Failure Modes & Mitigations
1. **Superposition Crosstalk / Capacity Ceiling**: Bundling too many items into a single hypervector degrades SNR; reliable recovery caps at $\sim 0.05D\text{–}0.15D$ items per bundled trace (e.g., ~500–1,000 items at $D=10\text{k}$). *Mitigation*: Use SDM's distributed *hard-location* address matrix (or per-project/per-register bundled prototypes + individual episode hypervectors for clean-up) rather than bundling an entire career into one vector.
2. **Lack of Innate Semantic Synonymy**: Purely random atomic token hypervectors treat `"SQLite lock"` and `"database busy"` as orthogonal. *Mitigation*: **Hybrid Projection**—generate a compact dense semantic vector (e.g., via Model2Vec, <1 ms) and project it into a binary hypervector via **SimHash / Random Hyperplane LSH** ($h = \text{sign}(R e)$), then algebraically *bind* ($\otimes$) it with structured symbolic roles (`project`, `register`, `polarity`, `file_path`). This yields both semantic generalization *and* compositional symbolic querying!

### 4.4 Authoritative References
- Bricken, T., & Pehlevan, C. (2021). *Attention Approximates Sparse Distributed Memory*. NeurIPS 2021. https://proceedings.neurips.cc/paper/2021/hash/c7e1249ffc03eb9ded908c236bd1996d-Abstract.html
- Kleyko, D., Rachkovskij, D. A., Osipov, E., & Rahimi, A. (2022/2023). *A Survey on Hyperdimensional Computing aka Vector Symbolic Architectures, Part I & II*. ACM Computing Surveys, 55(6) & 55(9). `arXiv:2111.06077` / `arXiv:2112.15424`
- Heddes, M., Nunes, I., Vergés, P., Kleyko, D., et al. (2023). *Torchhd: An Open Source Python Library to Support Research on Hyperdimensional Computing and Vector Symbolic Architectures*. JMLR 24. `arXiv:2205.09208` | Repo: https://github.com/hyperdimensional-computing/torchhd

---

## Paradigm 5: Spiking / Continuous-Time Dynamical Networks & Neural Synaptic Graphs (SYNAPSE / ACT-R Spreading Activation + LIF / CfC)

### 5.1 Neuroscience & Mathematical Mechanism
Unlike static vector lookup, biological recall is a **time-evolving dynamical process** where activation energy propagates across plastic synapses subject to membrane decay, firing thresholds, and inhibitory competition:

- **SYNAPSE** (Jiang et al., ACL 2026 Findings, `arXiv:2601.02744`, *"Empowering LLM Agents with Episodic-Semantic Memory via Spreading Activation"*): Directly solves *"Contextual Tunneling"* (where flat vector RAG misses logically linked facts lacking surface lexical overlap) by unifying **ACT-R** (Anderson) and **Spreading Activation** (Collins & Loftus) over an **Episodic–Semantic Graph** $G = (V_E \cup V_S, E_{\text{temp}} \cup E_{\text{abs}} \cup E_{\text{assoc}})$:
  1. **Dual-Anchor Seeding**: Query injects initial energy via both lexical (BM25) and dense semantic similarity.
  2. **Spreading Activation with Fan Effect**: Energy propagates across $T$ hops ($A \to B \to C$), diluted by node out-degree (**Fan Effect**, preventing generic hub nodes from flooding the graph).
  3. **Lateral Inhibition & Temporal Decay**: High-activation nodes actively suppress competing weak/noisy neighbors (winner-take-all sharpening), while ACT-R base-level activation decays as a power law over time: $B_i = \ln\left(\sum_{k=1}^n t_k^{-d}\right)$.
- **Leaky Integrate-and-Fire (LIF) Synaptic Dynamics**: Each memory node acts as a leaky integrator whose membrane potential $V_i(t)$ accumulates incoming synaptic currents $I_i(t) = \sum_j W_{ij} s_j(t)$ and leaks exponentially ($\tau_m \frac{dV_i}{dt} = -V_i + I_i(t)$), firing a spike only when $V_i(t) \ge \theta_{\text{fire}}$—producing **naturally sparse, event-driven multi-hop recall**.
- **Closed-Form Continuous-Time Neural Networks (CfC / LTC)** (Hasani, Lechner et al., *Nature Machine Intelligence* 2022, `github.com/raminmh/CfC`, `github.com/mlech26l/ncps`): Traditional Liquid Time-Constant (LTC) networks required expensive numerical ODE solvers. **CfC** derives a tight closed-form continuous-time solution:
  $$x(t) = \sigma(-f(x, I; \theta_f) t) \odot g(x, I; \theta_g) + \big[1 - \sigma(-f(x, I; \theta_f) t)\big] \odot h(x, I; \theta_h)$$
  This eliminates ODE solvers for **1 to 5 orders of magnitude speedup**, naturally handles **irregularly spaced timestamps $\Delta t$** (exactly like developer coding sessions—seconds between shell commands, days between sprints!), and runs in **< 1 ms on CPU** with tiny sparse **Neural Circuit Policy (NCP)** topologies (tens to hundreds of neurons).

### 5.2 Real-World CPU Footprint (CLI Hook vs. Sidecar)
- **Compute**: 2–3 iterations of sparse matrix-vector spreading activation + LIF threshold/k-WTA lateral inhibition over 10,000 nodes (avg degree 10 $\implies$ 100k edges) takes **2–10 ms on CPU** in pure NumPy/SciPy. A 64-neuron CfC temporal decay/gating cell executes in **< 1 ms on CPU**.
- **RAM & Storage**: 100k sparse edges (`src`, `dst`, `weight`, `edge_type`, `last_fired`) = **~3–5 MB in SQLite**, **~20–50 MB RAM** in-process.
- **Dependencies**: Pure `numpy` + `sqlite3` (for SYNAPSE/LIF spreading activation); optional tiny NumPy/ONNX-exported CfC cell (zero PyTorch runtime needed at inference).

### 5.3 Failure Modes & Mitigations
1. **Runaway Activation / Hub Explosion**: Without inhibition, multi-hop spreading turns the whole graph on. *Mitigation*: Enforce **Fan Effect** (dividing outgoing energy by $\text{deg}(u)^\alpha$), **Lateral Inhibition** (k-Winner-Take-All per hop), and strict hop cap ($T \le 3$).
2. **Threshold & Time-Constant Sensitivity**: Fixed firing threshold $\theta$ fails when graph density changes from 50 memories (day 1) to 10,000 memories (month 6). *Mitigation*: Adaptive quantile thresholds (top-$p$ / k-WTA) and CfC input-dependent time constants.
3. **Cold-Start Sparsity**: Early graphs have few edges. *Mitigation*: Dual-anchor seeding (BM25 + dense vector) guarantees graceful degradation to strong single-hop recall on day 1.

### 5.4 Authoritative References
- Jiang, H., et al. (2026). *SYNAPSE: Empowering LLM Agents with Episodic-Semantic Memory via Spreading Activation*. Findings of ACL 2026. `arXiv:2601.02744` — https://arxiv.org/abs/2601.02744
- Hasani, R., Lechner, M., Amini, A., Liebenwein, L., Ray, A., Tschaikowski, M., Teschl, G., & Rus, D. (2022). *Closed-form Continuous-time Neural Networks (CfC)*. Nature Machine Intelligence, 4, 992–1003. https://www.nature.com/articles/s42256-022-00556-7 | Repos: https://github.com/raminmh/CfC & https://github.com/mlech26l/ncps

---

## Section 6: The Enabling Layer — Local CPU Neural Encoders (CLI Hooks vs. Sidecar Reality Check)

Any brain-inspired continuous memory (Hopfield, Titans/TTT, CLS, Hybrid SDM, SYNAPSE) requires converting raw code/prompts/errors into neural vectors. **On consumer CPUs, the encoder runtime choice determines whether short-lived CLI hooks feel instantaneous or sluggish:**

| Encoder Stack | Cold-Start Latency (New CLI Process) | Single-Query CPU Latency | RAM Footprint | Install Size | Semantic Quality | Verdict for Crow Memory |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Model2Vec** (Static Distilled Embeddings, e.g., `potion-base-8M` / `32M`) | **< 0.1 s** | **< 1 ms** (20,000+ sent/s) | **50–150 MB** | **~30 MB** | Good (~5–10% below full Transformer) | **Best for Serverless CLI Hooks** (zero PyTorch/ONNX startup tax) |
| **FastEmbed / ONNX Runtime** (Quantized `bge-small` / `MiniLM` INT8) | **0.4–0.5 s** | **3–10 ms** | **200–500 MB** *(tune `enable_cpu_mem_arena=False` to prevent multi-core heap bloat)* | **~60 MB** | **High** (full contextual Transformer accuracy) | **Best for Persistent Local Sidecar / MCP stdio Server** (amortizes 0.5 s load once) |
| **Sentence-Transformers (PyTorch)** | **3.0–4.0 s+** | **15–50 ms+** | **1.5–2.5 GB+** | **1.5–3+ GB** | Maximum | **Disqualifying** for short-lived CLI hooks |

---

## Section 7: Architectural Synthesis — Recommended Brain-Inspired Blueprint for Crow Memory

No single isolated mechanism replicates human memory; the mammalian brain is a **hybrid architecture**. For a local-first Python + SQLite coding assistant (with both short-lived CLI hooks and an optional stdio MCP server), the evidence points to a **3-Layer Hybrid Neuro-Synaptic Architecture** running 100% on CPU with **zero PyTorch dependency**:

1. **Sensory Cortex (Fast Local Neural Encoder)**:
   - *CLI Hook mode*: **Model2Vec** (<0.1s cold start, <1ms encode) or cached ONNX if stdio MCP sidecar is alive.
2. **Hippocampal Fast Episodic Store + Sparse Modern Hopfield / SYNAPSE Spreading Activation**:
   - Store episodes in SQLite with dense embeddings (`float32`/`int8` BLOBs) + **HDC/VSA SimHash + Role-Binding** (`project ⊗ register ⊗ polarity`) for <1ms compositional filtering.
   - Replace flat cosine top-$k$ with **Sparse Modern Hopfield ($\alpha$-entmax) Pattern Completion** coupled with **SYNAPSE-style 2-hop LIF Spreading Activation** (with Fan Effect + k-WTA Lateral Inhibition) over an Episodic-Semantic Graph whose edge weights evolve via **Oja-normalized Hebbian / STDP plasticity** (linking error traces $\to$ fix traces when `PostToolUse` transitions from exit $\ne 0 \to 0$).
3. **Titans-Inspired Surprise Gate + CLS "Sleep" Consolidation**:
   - **Online (Awake)**: Compute a **Titans-style surprise score + momentum** (prediction error against local micro-MLP or nearest-attractor energy) to gate writes—automatically filtering redundant noise while aggressively encoding surprising bugs/decisions.
   - **Offline (Sleep / Session-End)**: Run **CLS Replay Consolidation** to distill recurring episodic clusters into Neocortical semantic rules (`arch`/`style`), apply **CfC/ACT-R continuous-time decay**, and prune low-energy synapses.

---

## Claims Register (Verify Mode Audit)

| Claim # | Statement | Verdict | Primary Citations |
| :--- | :--- | :--- | :--- |
| C1 | Modern Hopfield Networks have exponential storage capacity and single-step update mathematically equivalent to Transformer softmax attention. | **CONFIRMED** | Ramsauer et al. (ICLR 2021, `arXiv:2008.02217`); Millidge et al. (ICML 2022) |
| C2 | Sparse Modern Hopfield Networks ($\alpha$-entmax / sparsemax) eliminate dense softmax metastable mixing and provide tighter retrieval error bounds. | **CONFIRMED** | Hu et al. (NeurIPS 2023, `arXiv:2309.12673`); Santos/Martins et al. (ICML 2024, `arXiv:2402.13725`) |
| C3 | Google Research's Titans (2025) updates a deep neural long-term memory at test time using momentary surprise (gradient), past surprise (momentum), and an adaptive forgetting gate (weight decay); MIRAS (2025) generalizes this into 4 pillars. | **CONFIRMED** | Behrouz et al. (`arXiv:2501.00663`); Behrouz et al. (`arXiv:2504.13173`) |
| C4 | HippoRAG (NeurIPS 2024) and HippoRAG 2 (ICML 2025) operationalize Hippocampal Indexing Theory / CLS using a Knowledge Graph + Personalized PageRank, with HippoRAG 2 resolving early Graph-RAG's single-hop factual drop. | **CONFIRMED** | Gutiérrez et al. (`arXiv:2405.14831`, `arXiv:2502.14802`) |
| C5 | Larimar (ICML 2024) provides one-shot distributed episodic memory updates and selective forgetting 4–10× faster than gradient-based model editing. | **CONFIRMED** | Das et al. (ICML 2024, `arXiv:2403.11901`) |
| C6 | Transformer attention mathematically approximates Kanerva's Sparse Distributed Memory (SDM), and HDC/VSA supports algebraic binding/bundling/permutation with TorchHD (JMLR 2023) as a standard toolkit. | **CONFIRMED** | Bricken & Pehlevan (NeurIPS 2021); Kleyko et al. (ACM Computing Surveys 2022–2023); Heddes et al. (JMLR 2023) |
| C7 | SYNAPSE (ACL 2026 Findings) models LLM agent memory via ACT-R / Spreading Activation with Fan Effect, Lateral Inhibition, and Temporal Decay over an Episodic-Semantic Graph. | **CONFIRMED** | Jiang et al. (`arXiv:2601.02744`, Findings of ACL 2026) |
| C8 | Closed-form Continuous-time (CfC) networks bypass ODE solvers for 1–5 orders of magnitude speedup and tiny CPU-friendly memory footprints. | **CONFIRMED** | Hasani et al. (*Nature Machine Intelligence* 2022); `github.com/raminmh/CfC` & `github.com/mlech26l/ncps` |
| C9 | On CPU, Model2Vec achieves <0.1s cold start and 20,000+ sent/s (~50–150 MB RAM), FastEmbed/ONNX ~0.4–0.5s cold start (~200–500 MB RAM), whereas PyTorch Sentence-Transformers incurs 3–4s+ cold start and 1.5–2.5 GB+ RAM. | **CONFIRMED** | HuggingFace / MinishLab Model2Vec benchmarks; FastEmbed / ONNX Runtime CPU benchmarks |
