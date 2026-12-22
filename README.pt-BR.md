# PNSense — Predator/Nitro Sense for Linux

[English](README.md) · **Português (Brasil)**

Aplicativo nativo em GTK4 para monitorar e controlar notebooks Acer Nitro e Predator no Linux. Usa o **PNSense Driver**, baseado no [Linuwu-Sense](https://github.com/0x7375646F/Linuwu-Sense).

[Instalação](#instalação) · [Ventoinhas](#ventoinhas) · [Planos de energia](#planos-de-energia) · [Teclado RGB](#teclado-rgb) · [Diagnóstico](#diagnóstico-do-driver) · [Como contribuir](#como-contribuir)

## Painel e monitoramento

O PNSense escolhe o tema pela identificação DMI do notebook ou pela família detectada pelo driver. A captura do Nitro foi feita em um ANV15-51. A prévia do Predator usa uma identificação de modelo simulada.

| Nitro | Predator |
| --- | --- |
| ![Painel Nitro com destaques em laranja](docs/images/pnsense.png) | ![Painel Predator com destaques em ciano](docs/images/pnsense-predator.png) |

Os indicadores mostram a rotação das ventoinhas da CPU e da GPU em RPM. **Monitoring** exibe as últimas 120 amostras. A linha laranja ou ciano indica a temperatura em °C e a âmbar indica a carga em porcentagem. Um traço indica leitura indisponível. A GPU NVIDIA pode permanecer suspensa enquanto o aplicativo monitora o restante do sistema.

## Ventoinhas

Escolha **Auto** para deixar o firmware controlar a ventilação ou **Max** para usar a rotação máxima. Em **Custom**, desative **Auto** apenas na ventoinha que deseja ajustar. Solte o controle deslizante para aplicar uma velocidade entre 50% e 100%.

![Ajustes independentes da CPU e da GPU no modo Custom](docs/images/fans.png)

## Planos de energia

Selecione **AC** para uso na tomada ou **Battery** para uso na bateria. O perfil da fonte atual entra em vigor imediatamente. O outro fica salvo para quando você conectar ou desconectar o carregador. Os modos disponíveis dependem do firmware e da fonte de energia.

![Perfis Eco e Balanced na bateria de um Nitro](docs/images/power.png)

Selecione **AC → Performance** para ativar o perfil térmico da Acer e solicitar **Desempenho** no Linux ao mesmo tempo. Após atualizar, clique em Performance uma vez, mesmo se o botão já estiver marcado. No Nitro ANV15-51 com a RTX 3050 validada, o ajuste de +100 MHz continua independente. O modo combinado pode aumentar a temperatura e a rotação das ventoinhas. Veja [como conferir os dois perfis e o controle térmico](docs/gpu-profiles.pt-BR.md).

Em **Settings → Driver → Power profiles**, confira o perfil da Acer, o modo ativo do Linux e se o PNSense mantém a solicitação de Desempenho. Use **Refresh diagnostics** após trocar de modo.

## Configurações de hardware

Clique na engrenagem e abra **Hardware**. No Nitro ANV15-51, você pode limitar a carga a 80%, desligar a iluminação do teclado após 30 segundos de inatividade e iniciar a calibração da bateria na tomada. Outros modelos podem oferecer limite de carga via USB, som de inicialização, LCD Override ou CoolBoost.

![Configurações de hardware do Nitro ANV15-51](docs/images/hardware.png)

## Teclado RGB

Em **Settings → Keyboard RGB**, a prévia acompanha as alterações na roda de cores, nos valores RGB e no brilho. Use **Apply effect** ou **Apply zones** para enviar os ajustes ao teclado.

| Teclado inteiro | Zonas individuais |
| --- | --- |
| ![Iluminação laranja estática, roda de cores e valores RGB](docs/images/demo-rgb.png) | ![Quatro zonas coloridas com a primeira selecionada](docs/images/rgb-zones.png) |
| Selecione **All** e escolha o efeito abaixo da roda de cores. **Static** mantém uma cor fixa. **Breathing** pulsa na velocidade escolhida. | Clique em uma área do teclado ou selecione de **Zone 1** a **Zone 4**. Defina a cor de cada zona e aplique todas de uma vez. |

As duas prévias usam controles RGB simulados. O aplicativo mostra as opções que o driver disponibiliza. No Nitro ANV15-51 abaixo, o temporizador fica em **Hardware** e a aba RGB explica por que os controles de cor estão ocultos.

![Aba RGB em um Nitro sem iluminação de quatro zonas](docs/images/real-rgb.png)

## Diagnóstico do driver

Em **Settings → Driver**, confira o módulo ativo, o kernel, o DKMS, o Secure Boot e as permissões de escrita. Use **Refresh diagnostics** para atualizar as leituras e expanda **Kernel diagnostic log** para investigar erros. Em sistemas GNOME compatíveis, o botão da tecla NitroSense permite associar ou remover o atalho do aplicativo.

![Estado do driver, sensores e atalho NitroSense no Fedora](docs/images/driver.png)

## Instalação

Baixe o pacote da sua distribuição nas [releases do GitHub](https://github.com/enthonyaraujo/pnsense/releases). Na pasta do download, execute o comando correspondente.

- **Fedora**: `sudo dnf install ./pnsense-*.rpm`
- **Ubuntu / Debian**: `sudo apt install ./pnsense_*.deb`
- **Arch Linux**: `sudo pacman -U ./pnsense-*.pkg.tar.zst`

O pacote compila o PNSense Driver pelo DKMS e o ativa em hardware compatível. É necessário usar x86-64, Linux 6.14 ou posterior e os cabeçalhos correspondentes ao kernel. Com Secure Boot ativo, registre a chave de assinatura do DKMS do sistema.

### Migração do OpenSense

Instale diretamente o pacote PNSense e aceite a substituição proposta pelo gerenciador de pacotes. A série de versões do PNSense começou em 0.1.0. Mantenha a configuração antiga. No primeiro uso, o aplicativo copia os planos da tomada e da bateria se ainda não houver um plano do PNSense. Também migra o atalho gerenciado do GNOME e o serviço de energia habilitado na sessão.

Se `opensense` ou `linuwu_sense` estiver carregado, o aplicativo pode usá-lo até a reinicialização. Confira o driver ativo em **Settings → Driver**. Após reiniciar, verifique `lsmod | grep '^pnsense '` e `dkms status pnsense-driver`. Se a compilação falhar, instale os cabeçalhos correspondentes e use **Repair / Rebuild**.

Ao renomear um grupo reconhecido, o instalador preserva o GID e os membros. Se o Linuwu-Sense ainda estiver ativo, o serviço tenta novamente na inicialização após a troca do módulo. Se o nome de destino já existir, o grupo anterior é mantido. A migração abrange apenas regras gerenciadas e registros DKMS do pacote. Instalações independentes do Linuwu-Sense são preservadas. Revise regras personalizadas que carreguem módulos antigos.

## Compilação a partir do código-fonte

Instale as dependências da sua distribuição.

- **Fedora**: `gcc gtk4-devel glib2-devel meson ninja-build pkgconf-pkg-config polkit`
- **Ubuntu / Debian**: `build-essential libgtk-4-dev libglib2.0-dev meson ninja-build pkg-config policykit-1`
- **Arch Linux**: `base-devel gtk4 glib2 meson ninja polkit`

```bash
git clone https://github.com/enthonyaraujo/pnsense.git
cd pnsense
meson setup build
meson compile -C build
sudo meson install -C build
```

Na instalação pelo código-fonte, use **Settings → Driver** para instalar e carregar o módulo. Essa etapa requer `dkms` e os cabeçalhos do kernel.

Para gerar o pacote do Arch a partir do commit atual, execute na raiz do repositório. Um diretório novo evita reutilizar arquivos de versões anteriores.

```bash
out=$(mktemp -d)
cp packaging/arch/* "$out/"
version=$(git show HEAD:packaging/arch/PKGBUILD | sed -n 's/^pkgver=//p')
git archive --prefix="pnsense-$version/" -o "$out/pnsense-$version.tar.gz" HEAD
(cd "$out" && makepkg)
```

## Código-fonte do PNSense Driver

A versão do DKMS é independente da versão do aplicativo e muda quando o código do módulo é alterado.

O [código completo do driver](drivers/pnsense/README.pt-BR.md) faz parte deste repositório. O Meson inclui os fontes no pacote DKMS. Os créditos e avisos de licença originais permanecem no código C. Consulte os créditos com `modinfo pnsense`.

O driver verifica as respostas do firmware aos comandos das ventoinhas. Em modelos compatíveis, **Settings → Driver** também mostra as rotações de SYS2 e GPU2. Consulte o [protocolo das ventoinhas](docs/fan-protocol.pt-BR.md) para conhecer as limitações e os testes.

## Como contribuir

### Teste em um Nitro ou Predator

Você pode contribuir mesmo sem programar. Dois notebooks com o mesmo nome comercial podem ter GPUs, teclados ou firmwares diferentes. [Abra uma issue no GitHub](https://github.com/enthonyaraujo/pnsense/issues/new) em português ou inglês para contar o que funcionou, indicar uma opção ausente ou relatar um problema reproduzível.

Comece em **Settings → Driver** e confira as leituras em repouso. Teste um recurso compatível por vez, como trocar de plano na tomada e na bateria ou mudar a cor de uma zona do teclado. Depois, restaure os ajustes anteriores. Copie o modelo abaixo e preencha apenas o que testou.

```text
Modelo exato (ex. ANV15-51), CPU, GPU e versão da BIOS:
Distribuição, kernel (uname -r) e ambiente gráfico:
Versão do PNSense, formato do pacote e driver ativo:
Fonte de energia e recurso testado:
Passos e comportamento esperado:
Resultado observado (funcionou / falhou / opção ausente / não testado):
```

Nas ventoinhas, diferencie **0 RPM** de um traço (leitura indisponível). No RGB, informe se as teclas físicas acompanharam a prévia. Remova números de série, nomes de usuário e outros dados pessoais de imagens e logs antes de publicar.

### Contribua com código

Crie uma branch a partir da `develop` atualizada. Siga a seção de [compilação](#compilação-a-partir-do-código-fonte) até `meson compile` e execute `meson test -C build --print-errorlogs`. A instalação é opcional para esses testes. Para alterações no módulo, consulte os [testes do driver](docs/fan-protocol.pt-BR.md#como-testar-sem-instalar).

Abra um pull request para a `develop` com a mudança, seu objetivo e os resultados dos testes. Diferencie simulações de verificações em notebooks reais. Inclua capturas de tela se houver mudanças visuais.

## Licença

- PNSense — GPL-3.0-or-later ([LICENSE](LICENSE))
- PNSense Driver — [licença original](drivers/pnsense/LICENSE) e [origem do código](drivers/pnsense/README.pt-BR.md)
