# Wachenröder × London — auditoria de paridade

Data: 22/12/2026 · referência: `~/projetos/London-Seirei-Tanteidan-Recompiled`
Base auditada: branch `auto/dev` em `fffd26e` (tabela pt-BR 2.854/2.854 aprovada) + build
interpretador/headless. Disco local: `cache/track1.iso` (Track 1 cozido do CHD japonês,
189.337 setores); o CUE local de 5 faixas (t148) foi só referenciado, nunca versionado.

Este documento registra o que o runtime **realmente faz hoje** com o disco do usuário, o
que falta para chegar ao nível do London (jogo inteiro jogável, pt-BR revisado e integrado,
saves/memory card, launcher polido, QA do jogo todo, releases Windows+Linux) e as tarefas
abertas no kanban. Nenhum save, screenshot ou byte de jogo entra no repositório: os
artefatos de auditoria ficam em `cache/audit/` (ignorado pelo Git) e são apenas locais.

## Escopo do pedido (24/12/2026)

Paridade com o London Recompiled, **exceto**:

- o seletor de capítulo (o Wachenröder não tem capítulos; não criar uma fachada de capítulos);
- configurações de batalhas aleatórias, caso o Wachenröder não tenha batalhas aleatórias (não adicionar opções que o jogo não possui).

Fora dessas exclusões, o alvo é: launcher completo (home, prepare/import, settings, controls, music, language, saves, about; sem capítulos), campanha/cenas/batalhas, áudio, vídeo/VDP, saves/memory card e autosave, CD-DA/CHD, FMV, SCU/DMA, pt-BR/EN/JA no jogo, 60 fps/velocidade/rewind, controles, desempenho, QA completo e releases Windows+Linux.

Critério de paridade: a função funciona de ponta a ponta com o disco do usuário e é testada, não apenas a UI existe. Sem capítulo/random battle inventados. O mapa de tarefas e o status atual ficam nas seções abaixo e no kanban.

## Resumo executivo

O preview v0.1 está **mais avançado do que o README dizia**. Com o disco local e uma rota
de input na tela de seleção de personagem, o jogo sai do título, passa pelo prólogo e
pelas cenas de história, abre a seleção de personagem (`PSEL.PAC`, ~quadro 47.600) e
**entra no mapa tático da Batalha 1** (`MM01.PS`, ~quadro 53.600), com unidades, cursor,
AP/HP, menu de sistema, status, informações de turno e ataque com dano. O que segue não
verificado é a **campanha completa**: vencer a Batalha 1, voltar à história, salvar pelo
menu do jogo e seguir até o fim. O áudio do jogo deixou de estar mudo no trecho testado: com o patch dry PCM de 24/12 (236545b), um prologo de 4.500 quadros reporta `nonzero frames=2996` (antes 0), mas DSP/ADSR/timers/FM/DMA ainda não estão completos; VDP2
ainda tem vários `TODO(re)`, a AOT só cobre boot/título (a campanha roda no interpretador,
~28–32 fps headless) e a UI de batalha/PSEL ainda não é traduzida em pt-BR (o menu de sistema/turno da Batalha 1 passou a renderizar em pt-BR em `wach/i18n2`; PSEL e imagens seguem no original).

### Evidência principal (execuções locais reproduzíveis)

| Faixa (quadros) | O que aparece / foi lido | Observação |
|---|---|---|
| 0–800 | título | replay `tests/m3_replay.py`; 3.100 = prólogo, 4.050 = rua (hashes de `docs/m3-linux.md` conferidos) |
| 657–8.413 | `KT_01`, `OP_02`…`OP_09` | autosave de cena; cenas de narração/rua |
| 10.100–14.600 | quarto / ilustração da menina na janela | cena longa; leituras de `VOICE.ACX` |
| 14.600–35.600 | rua, `BGM.ACX` em streaming, `OP_11`/`OP_12`, taverna | cenas `OP_*`; diálogo pt-BR testado em ~35.600 |
| 35.600–47.600 | `BIGMAP.PAC`, `KT_02.PS`, `EVTTK01/02`, `MEM02`, `PP01`, `ZP16/17`, `EP04/05`; seleção de personagem | em 47.600 tela `SELECTED` com `PSELBG.PAC`/`PSEL.PAC` |
| 47.600–53.600 | rota PSEL → objetivo da missão → **Batalha 1** | `Right` (10–14), `A` (30–39), `Start` (60–100), depois cadência A/Start; lê `RAND00.PAC`, `MM01.PS`, `PP01/02/05`, `ZP07/ZP20`, `BG03ALL.PS`, `SPRTEX.PS` |
| 53.600 | mapa tático com Lucian selecionado, AP 00, HP 200/200 | menu de sistema (システムコマンド/ターン終了/ステータス/ターン情報/データ/コンフィグ/レーダー); `B` fecha; `C` confirma o item padrão (turno inimigo, dano 18); `Down Down C` abre ターン情報 (turno 1, claro, 20 °C, vitória=敵を全滅せよ, derrota=ルジアンの死亡) |

- A cadência só com `A`/`Start` **trava na tela PSEL** (estado mestre constante
  `b2512f44d7d4f2e1` entre 47.600 e 48.800; `run16`/`run17`). Foi preciso `Right` + `A`
  + `Start`; `tools/m3_battle.py` automatiza essa rota a partir de um save local no PSEL.
- `X` abre o status no PSEL; `A`/`C` confirmam; `B` fecha o menu de batalha; `Down`/`Up`
  navegam o menu de sistema.
- Desempenho headless (interpretador, sem AOT): 6.000 quadros em 187–211 s
  (≈28–32 fps; `run14`, `run17`, `run18`) — abaixo dos 60 Hz.

## Lacunas priorizadas (com tarefa no kanban)

| Prio | Subsistema | Lacuna comprovada | Tarefa |
|---|---|---|---|
| P0 | Campanha/batalha | Batalha 1 é alcançável e parcialmente interativa, mas **não há replay/teste que a vença e volte à história**; o texto do README (v0.1) ficou desatualizado | `t_8f4ad370` |
| P0 | Campanha | Após a Batalha 1, não se sabe onde a campanha para (31 mapas `MM01`–`MM31` no disco) | `t_1e69ec3c` (filha de `t_8f4ad370`) |
| P0 | SCSP/áudio | PCM dry/key-on/loops/pitch/pan/MVOL funcionando (prologo 4.500 quadros: `nonzero frames=2996`); DSP/ADSR/timers/FM/DMA ainda não modelados | `t_fd0b2800` → `t_450f60b2` |
| P1 | VDP2 | Color calculation (CCCTL/CCR ratios/CCMD/CCRTMD/special modes/CC window) e line windows (LWTA0/1, por linha, janela retangular) implementados com testes sintéticos; sprite window/rotação seguem `TODO(re)` | `t_fa547489` (parcial: CC/transp./line windows) |
| P1 | VDP1/VDP2 | Rotação/RBG1, tabela de rotação VDP1 (`TVMR` bit 1) e sombras seguem pendentes (`TODO(re)`); Batalha 1 usa 1,2 M de sprites distorcidos (opcode 2). CC de sprite VDP2 (SPCCEN/SPCCCS/CCRS) foi coberto agora | `t_2dd0b164` |
| P1 | AOT/desempenho | `--prepare` descobre só 380 quadros (boot/título, 5.206 blocos); campanha roda no interpretador a ~30 fps | `t_e78d5a5e` |
| P1 | Saves | `diag backup: dirty=0` até 53.600; salvar/carregar pelo menu do jogo (backup RAM Saturn) não verificado | `t_475d0afc` |
| P1 | Autosave | Heurística de “battle exit” por leituras de CD não foi testada numa batalha real | `t_9f6c5c02` |
| P2 | CD-DA/CD | ISO cozido não tem áudio; CUE de 5 faixas tem 4 trilhas; bloco de CD entrega o range inteiro de uma vez (timing TODO); CHD depende de `chdman` | `t_0226c459` |
| P2 | i18n | Tabela 100% aprovada; menu de sistema/turno da batalha já renderiza em pt-BR via `GameText`, mas PSEL (prompts/nome/status), valor de clima e imagens/vídeo seguem no original | `t_aa0e747f` |
| P2 | SCU/DMA | DSP do SCU é só stub; uso de DSP/modos de DMA do SCU ao longo do jogo não medido | `t_4b4ccfff` |
| P2 | FMV | 18 `.CAK` no disco, codec TODO(re); campanha inicial não os leu, mas uso no resto da campanha é desconhecido | `t_fb8928b7` |
| P3 | Launcher | Layout London no commit `b97c12f`; falta auditoria final página a página/visual | `t_edda03c9` |
| P3 | QA | Não existe QA do jogo todo em pt-BR (a referência London tem) | `t_ab19aff1` |
| P3 | Release | Nova release Windows+Linux com notas/README atualizados após campanha+QA | `t_0580648c` |

## Detalhe por subsistema

### 1. Campanha e batalhas (P0)

- **Verificado:** cenas até ~47.600; PSEL; objetivo da missão; Batalha 1 (~53.600) com
  mapa, sprites, cursor, HUD (AP/HP), menu de sistema, status, info de turno e ataque.
- **Não verificado:** concluir a Batalha 1 (condição de vitória/derrota), retorno à
  história, próximos mapas, uso da Batalha 1 como checkpoint de autosave, fim de jogo.
- **Input necessário no PSEL:** `Right` + `A` + `Start` (a cadência A/Start sozinha para).
  Ver `tools/m3_battle.py`; o save do PSEL pode ser gerado com `F5`/`--save-slot 2` ou
  `--make-psel-save DIR`. Slots antigos (`cache/audit/probes`, `run17`) têm checksum
  válido mas layout de estado anterior a `236545b` (2 bytes por voz SCSP a mais no
  arquivo de estado, sem bump da versão do slot), então `--load-slot` os recusa; o
  harness agora explica isso e exige um slot novo. Em HEAD, um slot novo no PSEL passa
  a rota e chega ao mapa da Batalha 1 (VRAM `19763dbedd45` → `960600d6feef`, 29 hashes
  de VRAM distintos na cauda em 900 quadros; screenshot com unidades). Com 6000 quadros
  o mesmo slot mostra o mapa com o menu `システムコマンド` (VRAM `19763dbedd45` →
  `913849f979d3`, 13 hashes distintos na cauda), sem enviar turno/vitória/retorno.
- **Pré-requisito de leitura:** `MM01.PS` já aparece numa leitura da cena de ~41.600;
  `PSELBG.PAC`/`PSEL.PAC` vêm em ~47.600 e `RAND00.PAC`/`SPRTEX.PS`/`BG03ALL.PS` antes
  do mapa em ~53.600.

### 2. Interpretador / AOT (P1)

- **Estado:** interpretador SH-2 cobre o jogo (0 ilegais nas execuções); `BlockRegistry`
  invalida páginas auto-modificadas. A AOT só é gerada no `--prepare` a partir de 380
  quadros (boot/título): 5.206 blocos, 72 M hits AOT vs 40 M fallback nesse trecho
  (`docs/re-notes.md`). A campanha/Batalha 1 executou `blocks: 0 registered` (fallback
  puro) nos replays de auditoria.
- **Lacuna:** descoberta/lift/AOT do caminho campanha+batalha, equivalência AOT×
  interpretador nesse trecho e desempenho (alvo: próximo de 60 Hz; hoje ~30 fps headless).
- **Tarefa:** `t_e78d5a5e`. Sem chutar endereços: usar fallback logs/checkpoints gravados.

### 3. VDP1 / VDP2 (P1)

- **Implementado nesta tarefa (worktree `wach/vdp2`):** cálculo de cor do VDP2
  `CCCTL` em 0xEC, `CCRNA/B/R/LB` em 0x108–0x10E, `CCMD` adição saturada, `CCRTMD`
  razão pelo topo/segunda imagem, razões 31:1..0:32, modos especiais 0–3 do
  `SFCCMD` e janela de cálculo de cor `WCTLD>>8`) e line windows (`LWTA0/1` bits
  15 e endereço ×4, tabela por linha com escala de resolução TVMD, interlace
  single-density compartilhando pares de linhas, `xend=0xFFFF` inválido e
  `start>end` = tela toda fora). Transparência de dot 0/RGB e janelas W0/W1
  (AND/OR) foram cobertas por testes; a janela de sprite VDP1 continua TODO.
- **Testes:** `tests/vdp2_test.cpp` (`wach_vdp2_test`) cobre razões 0/15/31, modos
  CCMD/CCRTMD, saturação de adição, janela CC, line windows retangulares/por
  linha/interlace, `start>end`, transparência on/off (BGON bit 8) e modos
  especiais 1/3 com MSB de CRAM/BMPNA. Nenhum asset de jogo é necessário.
- **Evidência no disco local:** replay de 3.100 quadros (título→prólogo) e rota
  PSEL→Batalha 1 (900 quadros, save local) produziram PPM e checkpoint idênticos
  ao binário de `auto/dev` (mesmos hashes; ver commit), sem regressão visual.
- **TODOs restantes em `src/runtime/vdp2.cpp`:** rotação/RBG1, tabela de rotação
  VDP1 (`TVMR` bit 1), sombras VDP1/VDP2, sprite window, line color screen, color
  offset e gradation/extended color calculation. A seleção do menu de sistema
  ainda depende de o jogo exercitar CC/janelas; não foi alegado pixel-oráculo.

- **TODOs observados em `src/runtime/vdp2.cpp` antes desta tarefa:** line windows + VDP1 (linha 130),
  sprite window (159), color calculation alpha/line screen/offset (642), tabela de
  rotação VDP1/TVMR bit 1 (807), shadow aproximado (841), sprite color calc/CCCTL (870),
  RBG1 rotação desligado (1104). `vdp2.hpp` também marca limites.
- **Evidência de bug/limite (histórico):** no menu de sistema da Batalha 1, `Up`/`Down` alteram
  `wram_h`/`cram` no checkpoint, mas o PPM renderizado é **idêntico pixel a pixel** ao
  estado sem input (`probes_battle/none` × `up_hold`/`down_hold`); o item selecionado não
  aparece. Cenas de quarto/rua mostram grandes áreas azuis chapadas sem comparação com
  oráculo (não afirmamos que sejam bug sem essa comparação).
- **VDP1:** opcodes usados na Batalha 1: 1=6.708, 2=1.215.183 (distorcidos), 4=2.666,
  8/9/10=6.000 cada; `edsr=3 tvr=0 ptmr=2`. Rotação/rotação RBG e sombras seguem parciais.
- **Testes:** agora há `wach_vdp2_test` (sintético, determinístico); VDP1 ainda sem
  testes de render próprios.

### 4. SCSP / CD / áudio (P0/P2)

- **Estado observado (atualizado 24/12):** em 53.600 quadros o 68k executa ~1,22 bilhão de passos sem opcode
  desconhecido; `scsp`: slot_writes=184, keyon=126, ctrl_writes=49.334, keyed=0,
  mvol=0, scieb=7a00, scipd=180, mcieb=2000, mcipd=1c0; slots 12/14/15 com dados de
  início/loop/fim; RAM de som 406.592/524.288 bytes não nulos. Em 1.600 quadros, MVOL
  oscilou 0x0201..0x020F no registrador 0x400 (126 escritas) e houve 241 key-ons.
  O commit 236545b implementa key-on por slot, PCM8/16, SA/LSA/LEA, loops, OCT/FNS,
  pan/DISDL/MVOL e monitora seco slots que só alimentam o DSP; um prologo de 4.500
  quadros reporta `audio ... nonzero frames=2996` (antes 0).
- **Sintoma residual:** o mix seco agora tem PCM, mas ainda falta DSP/ADSR/timers/FM/DMA
  para roteamento/fidelidade; não trate `nonzero frames=0` como sintoma geral de novo
  sem repetir o teste com o build atual.
- **CD-DA:** ISO cozido tem 0 trilhas de áudio; CUE de 5 faixas (t148) tem 4; `m3_disc`
  testa Play/Seek/3 s por trilha, mas isso não é audição no jogo. `cd_block.cpp` entrega o
  range inteiro por tick (pacing 150 setores/s TODO) e só aceita uma trilha por vez.
- **Tarefas:** `t_fd0b2800` (PCM seco: KYONB/KYONEX, SA/LSA/LEA, PCM8/16, MVOL, testes),
  `t_450f60b2` (ADSR, timers/IRQ, DSP/FM, DMA), `t_0226c459` (CD-DA/CUE/CHD/timing).

### 5. Input / pad (OK, documentado)

- O pad digital via SMPC INTBACK respondeu a todas as ações testadas: título/diálogos
  (A/Start), PSEL (`Right`, `A`, `Start`, `X` status), batalha (`B` fecha menu, `C`
  confirma, `Down`/`Up` navegam, `X` status). Remapeamento teclado/gamepad e teste SDL
  virtual existem (`tests/pad_sdl.cpp`, `wach_pad_test`).
- Não há suporte a 3D Control Pad/analógico (SMPC devolve ID 0x02 digital); o jogo não
  exigiu até a Batalha 1. Sem tarefa dedicada enquanto não houver evidência de uso.

### 6. Saves / memory card (P1)

- **Funciona:** `backup_ram.bin` de 32 KiB, slots manuais 1–10, slot automático 1,
  preview/recuperação/`previous.lstr`, retomada determinística (testes `wach_saves_test`,
  `tests/saves_disc.py` no prólogo). `--load-slot`/`--save-slot` funcionam; salvar no PSEL
  e recarregar reproduziu a entrada da batalha nos probes.
- **Lacuna:** em 53.600 quadros o jogo **não gravou** backup Saturn (`backup dirty=0`);
  ainda não se chegou a um menu/ponto de salvar do jogo nem se testou reiniciar e carregar
  o save do próprio jogo. O autosave por heurística de CD (“battle exit”) não passou por
  uma batalha real.
- **Tarefas:** `t_475d0afc` (backup RAM do jogo) e `t_9f6c5c02` (autosave através da
  Batalha 1). Referência de paridade: memory card do London.

### 7. i18n / glifos (P2)

- Tabela `strings/pt-BR.json`: **2.854 entradas, 100% approved** (commit `fffd26e`,
  validador 0 erros/0 warnings). O overlay em jogo (`GameText`) traduz diálogo/opções;
  captura local em ~35.600 mostra caixa pt-BR com acentos corretos e sem corte.
- **Batalha (corrigido em `wach/i18n2`):** o menu de sistema (`MM01.PS:2`, 7 campos)
  agora é reconhecido com tinta branca `0xF8F8F8` (o diálogo usa cinza `0xA0A0A0`), sem
  misturar cores na extração de glifos; 5 rótulos foram encurtados para caber no campo
  (ex.: `Info. turno`, `Temp.`, `Comum`, `Sem eq.`). Evidência local: estado da Batalha 1
  (quadro 53.600) carregado em worktree base `ab0dd56` (compatível com o save) mostra os
  7 rótulos em pt-BR e a tela `ターン情報` com `Turno atual/Clima/Temp./Vence/Perde` em
  pt-BR, com hashes de estado idênticos ja-JP × pt-BR; o valor dinâmico de clima (`晴れ`)
  permanece japonês.
- **Lacuna comprovada:** em ~47.600 (PSEL) a captura pt-BR segue **idêntica** à ja-JP:
  `SELECTED`, prompts `A.C/X/START`, nome/status e arte são gráficos/imagem embutidos,
  não tabelas de script localizáveis estaticamente; textos em imagem e vídeos ficam fora
  do overlay (`docs/GAME_TEXT.md` reconhece cobertura parcial). Nenhum texto novo foi
  inventado para essas imagens; a contagem segue 2.854.
- **Bloqueio de validação no HEAD:** saves locais de 22/12 (PSEL/Batalha 1) são
  incompatíveis após `236545b` (`state.cpp` passou a serializar `ended`/`backward` por
  voz SCSP); `--load-slot 2` responde `slot missing, damaged or incompatible`. A captura
  de batalha acima foi feita no worktree legado `ab0dd56` com o mesmo código de `GameText`
  e a mesma tabela; gerar novo save pelo HEAD exige replay até ~53.600.
- **Tarefas:** `t_aa0e747f` (UI de batalha/PSEL) e QA final `t_ab19aff1`.

### 8. Launcher / release / QA (P3)

- Launcher London-style no commit `b97c12f` (home com cartão de ações, páginas, About,
  saves com preview, aviso de tradução por IA, idioma do jogo, música, controles,
  simplificação de opções de vídeo). Limitações conhecidas em `docs/LAUNCHER.md`
  (SDL3 para launcher; música requer SDL3; mapa de títulos/compositores parcial).
- **Lacunas:** auditoria visual/funcional final contra o London (`t_edda03c9`), QA completo
  em pt-BR (`t_ab19aff1`) e release v0.2 com README/notas atualizados (`t_0580648c`).
- **Estado do README:** o texto “campaign doesn't run to the end / battles not playable”
  foi refinado nesta auditoria para não negar a Batalha 1 alcançada e não prometer a
  campanha completa; a release final deve atualizar de novo com o resultado do QA.

## O que foi corrigido nesta auditoria

1. **`tools/m3_battle.py` + `tools/tests/test_m3_battle.py`:** rota de input verificada
   do PSEL para a Batalha 1, com detecção objetiva (muda o estado mestre após a rota) e
   testes unitários dos eventos. Antes o harness só usava A/Start e nunca passava do PSEL.
2. **`README.md` e `docs/m3-linux.md`:** estado real documentado (Batalha 1 alcançável;
   campanha completa/áudio/saves do jogo ainda não verificados; rota PSEL e evidências).
3. **`docs/WACHEN-PARITY.md`:** esta auditoria e a fila de tarefas.
4. **`src/runtime/vdp2.cpp` + `tests/vdp2_test.cpp`:** color calculation do VDP2
   (razões, CCMD/CCRTMD, janela de CC, modos especiais, CC de sprite) e line
   windows (LWTA0/LWTA1, escala TVMD, interlace, `start>end`) implementados com
   `wach_vdp2_test` sintético; PPM/checkpoint de 3.100 quadros e da rota
   PSEL→Batalha 1 idênticos ao binário anterior.

## Limites desta auditoria

- Não houve comparação pixel a pixel com um emulador oráculo (Ymir/Mednafen); os artefatos
  visuais (áreas azuis, destaque de menu invisível) estão registrados como suspeitas
  baseadas em estado/CRAM/pixels, não como diagnóstico fechado.
- Os replays usaram o ISO cozido sem trilhas de áudio; CD-DA e CHD direto no runtime não
  foram exercitados aqui (a conversão CHD→CUE/BIN é feita pelo `--prepare` via `chdman`).
- Nenhum endereço, opcode ou formato foi adivinhado: tudo acima veio de execuções locais
  com o disco do usuário e das ferramentas do repositório. Saves, PPMs, logs e o binário
  instrumentado de diagnóstico ficam em `cache/audit/` e não são versionados.
