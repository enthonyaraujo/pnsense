# Energia do Linux e ajustes da NVIDIA por perfil térmico

[English](gpu-profiles.md) · **Português (Brasil)**

A combinação verificada é o **Acer Nitro ANV15-51** com NVIDIA de ID PCI `10de:25ac` e subsistema `1025:171e` (RTX 3050 Laptop de 6 GB). Outras placas, inclusive GPUs diferentes vendidas no mesmo modelo, mantêm os perfis térmicos normais. Os ajustes ficam desativados se faltar identificação, houver vários dispositivos de vídeo NVIDIA ou o perfil de plataforma do PNSense estiver ausente.

| Nome na interface | Perfil do kernel | Comportamento adicional |
| --- | --- | --- |
| Performance | `balanced-performance` | Na tomada, solicita +100 MHz na GPU e adapta a política do Linux à demanda |
| Balanced | `balanced` | Desfaz os ajustes do PNSense |
| Quiet | `quiet` | Solicita WhisperMode na tomada, se disponível |
| Eco | `low-power` | Solicita WhisperMode, se disponível. Na bateria, reduz brilho e volume e desliga a iluminação do teclado compatível |

## Desempenho do Linux na tomada

Na configuração acima, selecione **AC → Performance**. No Linux, esse perfil do firmware se chama `balanced-performance`. O TuneD do Fedora testado reconhecia `balanced`, `quiet` e `low-power`, mas ignorava `balanced-performance`. Por isso, a CPU podia continuar com uma política balanceada.

A cada dois segundos, o serviço da sessão confere se o plano salvo da tomada e o perfil ativo do firmware indicam Performance. Os limites abaixo são escolhas do PNSense para a configuração validada.

- Solicita Desempenho temporariamente no Linux após três amostras consecutivas com carga da NVIDIA de pelo menos 50% e temperatura do pacote da CPU abaixo de 80 °C. Outros trabalhos gráficos também podem ativar a solicitação.
- Libera a solicitação após três leituras abaixo de 20% de carga ou na primeira verificação com GPU suspensa, leitura indisponível ou CPU a 90 °C ou mais. Depois de uma leitura quente, aguarda pelo menos 60 segundos antes de reavaliar. Em repouso, se a GPU continua acordada, as consultas de carga ficam espaçadas por pelo menos dez segundos. O serviço evita consultar a NVML quando detecta a GPU suspensa.
- Trocar de plano, desconectar o carregador ou parar o serviço libera a solicitação. Se o usuário cancelar a solicitação, o PNSense respeita a escolha até sair e entrar novamente no plano.

A solicitação usa a API Power Profiles do D-Bus. Sem ela, vale a política do ambiente gráfico. Deixe o Linux em Balanceado para permitir frequência adaptativa. Selecionar Desempenho manualmente no sistema ou mantê-lo por outro aplicativo pode elevar o mínimo da CPU. O perfil do firmware e o ajuste da GPU funcionam independentemente dessa solicitação. O firmware ainda pode manter as ventoinhas mais rápidas que em Balanced.

O TuneD pode redefinir o firmware para Balanced durante a troca de política. Nessa transição, o PNSense verifica uma vez se o plano da tomada continua selecionado e, se necessário, reaplica o perfil correspondente.

### O que foi validado

No teste sem jogo com a versão adaptativa, o mínimo permaneceu em 10% com Turbo habilitado e Performance no firmware. As transições de carga foram testadas com amostras simuladas. No teste anterior com solicitação contínua no Fedora com i5-13420H, o governador passou de `powersave` para `performance`, a preferência de energia passou de `balance_performance` para `performance` e o percentual mínimo de desempenho do Intel P-State passou de 10 para 100. Esse percentual define uma política de desempenho e não representa uso de CPU. O consumo elétrico e o aquecimento podem aumentar. Os limites de potência de longa e curta duração permaneceram em 65 W e 115 W. A NVML confirmou +100 MHz na GPU. A volta ao Balanced liberou a solicitação e o ajuste gráfico. O PNSense não escreve em multiplicadores, tensões ou limites de potência da CPU.

Com o notebook na tomada, confira o firmware, a política de energia e a GPU separadamente.

```sh
cat /sys/firmware/acpi/platform_profile
busctl --system get-property org.freedesktop.UPower.PowerProfiles /org/freedesktop/UPower/PowerProfiles org.freedesktop.UPower.PowerProfiles ActiveProfile ActiveProfileHolds
cat /sys/devices/system/cpu/cpufreq/policy0/energy_performance_preference
journalctl --user -b -u pnsense-power.service
journalctl -b -u pnsense-gpu.service
```

Para comparar FPS, repita a mesma cena na tomada com a mesma resolução, ajustes gráficos e temperatura inicial. Registre FPS médio e os 1% piores quadros (1% low) em Balanced, Performance só no firmware e Performance combinado. Para isolar o efeito da política da CPU, confirme que o perfil do firmware e o ajuste da GPU coincidem nos dois últimos testes. As verificações dos perfis não comprovam ganho de FPS nem paridade com o Windows.

## Frequência da GPU

A unidade do driver inicia `pnsense-gpu.service`. O serviço de sistema não oferece socket de comandos nem aceita frequências fornecidas pelo usuário. Ele acompanha o perfil efetivo do driver, inclusive mudanças por atalhos ou outros programas. A [API de ajuste de frequência da NVML](https://docs.nvidia.com/deploy/nvml-api/latest/api/group__nvmlDeviceQueries.html) pode exigir privilégios administrativos. Por isso, o serviço faz as alterações e a interface GTK roda como usuário comum.

A cada dois segundos, o serviço verifica a alimentação e o estado da GPU. Adia operações durante a suspensão e libera a NVML entre operações. Identifica a GPU pelo barramento PCI, verifica a faixa gráfica P0 e só aplica o ajuste a partir de zero. Preserva ajustes de outras ferramentas e confirma o valor por leitura após a escrita.

Ao sair de Performance, desconectar o carregador ou parar o serviço, ele remove apenas os +100 MHz que aplicou, desde que o valor não tenha mudado. Se a GPU estiver suspensa, a verificação ocorre ao despertar. Um arquivo privado mantém o registro do ajuste entre reinicializações automáticas do serviço. O ganho real de frequência e FPS varia.

Consulte `journalctl -b -u pnsense-gpu.service`. A ferramenta `pnsense-gpu --check` instalada em libexec lê a faixa e o ajuste atual sem alterá-los, mas pode despertar a GPU. Para manter os perfis térmicos sem overclock automático, execute `sudo systemctl mask --now pnsense-gpu.service`. Para reativar, remova a máscara com `systemctl unmask` e inicie o serviço.

## Recursos da sessão

O serviço do usuário `pnsense-power.service` só aplica estes recursos quando o perfil ativo corresponde ao plano salvo para a fonte de energia atual. Essas operações dispensam Polkit.

- O WhisperMode exige os controles nativos opcionais NVAPI JPAC da NVIDIA, uma única GPU e confirmação de suporte. Se alguma verificação falhar, o estado é preservado. O serviço não força a ventilação nem usa um limitador de quadros como substituto. Se o WhisperMode já estiver ativo, permanece assim. Uma nova solicitação usa Quiet com mínimo de 45 FPS. Se um comando posterior for rejeitado, o serviço solicita a desativação. O driver Linux 620.85.02 testado no ANV15-51 não expôs as interfaces JPAC. Esse caminho foi testado apenas com um provedor simulado.
- Na bateria, Eco limita a 40% o brilho do painel Intel e o volume da saída padrão. Solicita brilho zero em `acer::kbd_backlight`, se disponível. O brilho usa permissões da sessão logind. O áudio requer `pactl` e canais com níveis iguais. O serviço ignora dispositivos indisponíveis, preserva níveis abaixo do limite e só restaura valores que ainda correspondam ao limite aplicado. Antes de restaurar o áudio, confere o nome da saída padrão. Os valores ficam na memória enquanto o serviço de energia estiver em execução.

## Evidências de compatibilidade

O modelo e o ajuste gráfico vêm da entrada PCI correspondente no NitroSense 5.2.84 para Windows x64 e da tabela de modos do serviço de hardware. Performance seleciona Extreme. Turbo é um modo distinto do firmware. A sequência nativa do WhisperMode usa 45, embora uma mensagem de diagnóstico mencione 60. A presença da interface no Windows não garante suporte no Linux. O PNSense dispensa binários e arquivos de configuração da Acer para compilar e executar.

### Comparação com o Windows

Análise estática do NitroSense 5.2.84 x64, `AcerHardwareService.exe` (SHA-256 `77672fd3ea582902c11796337c39e4bce8ebaa4c093c638749bc480742672ba0`).

- Em `0x14000cee0`, a rotina envia ao WMI o ajuste `0x0b` com o modo no byte seguinte. Performance corresponde ao modo 4 (`0x040b`), também enviado pelo PNSense neste modelo. O modo 4 seleciona o nível 2 da GPU. REA `ev_ae1be4300502630aaec17aafc6a7d2892afb80c99f2b85d7175ca274a5a94e26`.
- Em `0x14000d160`, a rotina da GPU aplica frequências específicas da placa. Na entrada PCI correspondente em `Nitro ANV15-51.ini`, Extreme indica +100 MHz no núcleo gráfico e ajuste de 0 MHz na memória. REA `ev_b4cd1b767503a6eb7958d69dc361af0beb6fc4a5ce8242b9f0f7b59a07a18e37`.

Não foi identificado overclock direto da CPU nessas rotinas. O comportamento interno do firmware e a política do Windows em execução permanecem sem validação. A solicitação temporária de Desempenho no Linux é uma decisão do PNSense.
