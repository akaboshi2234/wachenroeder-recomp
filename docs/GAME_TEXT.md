# Texto do jogo (GS-9183, V1.005)

No launcher, use **Idioma → Idioma do jogo**, ou passe `--language pt-BR`.
O idioma da interface é independente. Japonês mantém a imagem original.
Para inglês, forneça uma tabela local `strings/en-US.json` com `locale` igual a
`en-US` e `ref_en` por ID; o modelo distribuído é vazio. Não publique referências.

`GameText::present` compõe uma cópia do quadro nativo de 320×224. Não escreve na
RAM, no save nem na imagem do disco. Em vez de usar um cronômetro, compara o banco
expandido com o índice e os glifos visíveis com a fonte do próprio jogador na RAM.
`tools/i18n/game_index.py original.iso` recria o índice de tamanhos e assinaturas.
Os offsets são relativos à WRAM baixa: 0xb0000 (VTKALL), 0xb5000 (OPMES),
0xf6000 (eventos); a fila de mensagens na WRAM alta +0x72368 ajuda no desempate.
As opções desenhadas como imagem usam a máscara das letras fixas, preservando os
controles e o cursor. Campos fixos de comandos, locais e itens exigem banco alinhado
a setor e sequência de glifos completa. A fonte latina é independente da original.

O menu de sistema da batalha (`MMxx.PS:2`, compartilhado por `MM01`–`MM31`) é um
campo fixo de 16 células desenhado com tinta branca `0xF8F8F8`; o diálogo usa tinta
cinza `0xA0A0A0`. O extrator tenta cada cor separadamente para não contaminar um
glifo com pixels do mapa. Textos que não cabem na largura original são mantidos no
original (o compositor não corta); por isso alguns rótulos da tabela foram encurtados
(ex.: `Info. turno`, `Temp.`, `Comum`, `Sem eq.`).

Cobertura parcial. O número de entradas da tabela não é uma contagem de telas
validadas. O menu de sistema e a tela de informação de turno da Batalha 1 foram
validados localmente em pt-BR (o valor dinâmico de clima `晴れ` permanece japonês);
o PSEL (`SELECTED`, prompts `A.C/X/START`, nome/status) e imagens/vídeos são
gráficos embutidos sem tabela de script localizável e permanecem no original.
Outras posições de memória, cores, layouts, texto ainda aparecendo, imagens, vídeos
ou páginas ambíguas podem mostrar o original. A referência inglesa pode ter divisões
de páginas diferentes. Não há tradução automática de imagens arbitrárias.

## Regressão local

`python3 tests/game_text_disc.py build-portable/WachRecomp cache/track1.iso`
compara os rastros de execução completos e os pixels em japonês e português no
menu Opções e no diálogo da janela. Para verificar nomes, repita o padrão de A/Start
do segundo teste até o quadro 14130 (Lucian no quarto). Testes sem disco: CTest
inclui acentos, cobertura de caracteres, quebra de linha da tabela pública e
`test_game_text_battle_overlay` (banco sintético `mm01.02.` com tinta branca e cinza).

Saves locais anteriores a `236545b` (PSEL/Batalha 1) não carregam no HEAD atual:
`state.cpp` passou a serializar `ended`/`backward` por voz SCSP (`--load-slot 2`
responde `slot missing, damaged or incompatible`). A captura da Batalha 1 foi feita
em worktree legado `ab0dd56` com o mesmo `GameText`/tabela e hashes de estado
idênticos ja-JP × pt-BR; um novo save precisa ser gerado pelo HEAD via replay.
