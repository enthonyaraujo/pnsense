# Energia do Linux e ajustes da NVIDIA por perfil térmico

[English](gpu-profiles.md) · **Português (Brasil)**

A combinação verificada é o **Acer Nitro ANV15-51** com NVIDIA de ID PCI `10de:25ac` e subsistema `1025:171e` (RTX 3050 Laptop de 6 GB). Outras placas, inclusive GPUs diferentes vendidas no mesmo modelo, mantêm os perfis térmicos normais. Os ajustes da GPU ficam desativados se faltar identificação, houver vários dispositivos de vídeo NVIDIA ou o perfil de plataforma do PNSense estiver ausente.

| Nome na interface | Perfil do kernel | Comportamento adicional |
| --- | --- | --- |
| Performance | `balanced-performance` | Na tomada, solicita Desempenho no Linux e +100 MHz no núcleo da GPU compatível |
| Balanced | `balanced` | Desfaz os ajustes do PNSense |
| Quiet | `quiet` | Solicita WhisperMode na tomada, se disponível |
| Eco | `low-power` | Solicita WhisperMode, se disponível. Na bateria, reduz brilho e volume e desliga a iluminação do teclado compatível |

## Performance da Acer e frequência da CPU

Selecione **AC → Performance** no PNSense. O perfil Acer deve indicar `balanced-performance` e o Linux, `performance`. Após atualizar, clique uma vez em Performance para ativar a combinação no plano salvo. Planos antigos mantêm o comportamento anterior até essa seleção.

O serviço de sessão `pnsense-power.service` pede Desempenho pela interface PowerProfiles do TuneD ou do power-profiles-daemon e confirma o modo ativo. A solicitação permanece com a janela fechada. Sair de Performance, retirar o carregador ou parar o serviço libera a solicitação. O Linux decide o perfil resultante conforme o modo anterior e outras solicitações. Uma troca manual no GNOME tem prioridade. Para ativar a combinação de novo, selecione Performance no PNSense. O serviço também restaura o plano salvo ao iniciar, retomar da suspensão ou reconectar a fonte.

O TuneD pode redefinir temporariamente o perfil Acer ao trocar a política do Linux. O PNSense confere o perfil após a troca e mais uma vez após 650 ms. Consulte o registro do serviço de sessão para confirmar a solicitação. Se o provedor estiver ausente, recusar o pedido ou priorizar Economia de energia, o controle do firmware continua disponível. A solicitação do Linux exige o perfil `balanced-performance` do driver PNSense. O ajuste da GPU continua restrito à placa validada.

### Configuração automática

Os pacotes para Ubuntu 26.04 e Arch Rolling solicitam `power-profiles-daemon` ou um provedor compatível. No Fedora 45, o pacote aceita o TuneD com `tuned-ppd` ou outro provedor de PowerProfiles. O PNSense procura primeiro um serviço ativo nas duas interfaces D-Bus compatíveis. Ao selecionar Performance na tomada, ele pode iniciar um provedor inativo pelo D-Bus. Abrir o diagnóstico não inicia o provedor.

**Settings → Driver → Power profiles** mostra separadamente os perfis atuais da Acer e do Linux. **Held by PNSense** confirma uma solicitação ativa de Desempenho pelo aplicativo. **Available, no PNSense hold** indica que o Linux oferece Desempenho e o aplicativo está sem solicitação ativa. Uma mudança manual ou um pedido de economia de energia pode ter prioridade. Use **Refresh diagnostics** para consultar os dois perfis novamente.

Um serviço mascarado, um gerenciador sem a API PowerProfiles (como o TLP isolado) ou hardware sem Desempenho no Linux pode limitar o controle ao firmware. O PNSense preserva os outros gerenciadores e a política de CPU do sistema.

### CPU e ventoinhas

**O modo combinado pode aumentar a temperatura e o ruído.** No Fedora testado, o TuneD em Desempenho assume a política da CPU. O PNSense respeita essa escolha e não consegue aplicar a preferência de eficiência a 78 °C enquanto o governador estiver em `performance`. Se houver limitação térmica, volte a **Balanced**.

A proteção complementar abaixo só opera no i5-13420H da configuração validada quando as 12 políticas estão online, com Intel P-State ativo, governador `powersave` e preferência de energia e desempenho (EPP) em `balance_performance`.

- Em Performance na tomada e com a RTX ativa, o serviço consulta a temperatura do pacote da CPU a cada 500 ms. Ele mantém a preferência normal do Linux mesmo quando a GPU está a 100% de uso.
- A partir de 78 °C, o serviço solicita `balance_power` e verifica a leitura nas 12 políticas. Só restaura `balance_performance` após 20 segundos seguidos com leituras de até 70 °C. Uma leitura acima de 70 °C reinicia a espera.
- Ao sair de Performance, desconectar a fonte, suspender a GPU, perder o sensor ou parar o serviço, o PNSense libera apenas os ajustes que ainda controla. O gerenciamento térmico da CPU preserva o perfil Acer e o ajuste gráfico de +100 MHz enquanto o perfil e a alimentação permitirem.
- Os limiares são experimentais. A [preferência do Intel P-State](https://docs.kernel.org/admin-guide/pm/intel_pstate.html) influencia a escolha de frequência. A temperatura ainda pode subir entre leituras. A build `77afe12` ativou EPP `performance` durante o teste no Red Dead 2, antes de um pico de 100 °C. A carga da GPU deixou de acionar essa mudança. A seleção explícita de Performance solicita o modo do Linux. A validação térmica e de FPS exige outra medição no notebook.

Ao selecionar **Balanced** ou **Performance**, o PNSense usa **Auto** por padrão. O firmware adapta as rotações à temperatura. Selecionar Auto, Max ou Custom salva o par confirmado por perfil e fonte de alimentação em `power_plans.ini`. A restauração ocorre ao selecionar o perfil ou restaurar o plano da sessão. Em Eco e Quiet, o driver seleciona Auto na troca de perfil.

Com o notebook na tomada, confira o firmware, a política de energia e a GPU separadamente.

```sh
cat /sys/firmware/acpi/platform_profile
busctl --system get-property org.freedesktop.UPower.PowerProfiles /org/freedesktop/UPower/PowerProfiles org.freedesktop.UPower.PowerProfiles ActiveProfile ActiveProfileHolds
cat /sys/devices/system/cpu/cpufreq/policy0/energy_performance_preference
journalctl --user -b -u pnsense-power.service
journalctl -b -u pnsense-gpu.service
```

Para comparar FPS, repita a mesma cena na tomada, com a mesma resolução, ajustes gráficos, política de CPU e temperatura inicial. Registre o FPS médio e o indicador de 1% low em Balanced e Performance do PNSense. A confirmação do perfil e do ajuste da GPU, por si só, não comprova ganho de FPS.

## Frequência da GPU

A unidade do driver inicia `pnsense-gpu.service`. O serviço de sistema não oferece socket de comandos nem aceita frequências fornecidas pelo usuário. Ele acompanha o perfil efetivo do driver, inclusive mudanças por atalhos ou outros programas. A [API de ajuste de frequência da NVML](https://docs.nvidia.com/deploy/nvml-api/latest/api/group__nvmlDeviceQueries.html) pode exigir privilégios administrativos. Por isso, o serviço faz as alterações e a interface GTK roda como usuário comum.

A cada dois segundos, o serviço verifica a alimentação e o estado da GPU. Adia operações durante a suspensão e libera a NVML entre operações. Identifica a GPU pelo barramento PCI, verifica a faixa gráfica P0 e só aplica o ajuste a partir de zero. Preserva ajustes de outras ferramentas e confirma o valor por leitura após a escrita.

Ao sair de Performance, desconectar o carregador ou parar o serviço, ele remove apenas os +100 MHz que aplicou, desde que o valor não tenha mudado. Se a GPU estiver suspensa, a verificação ocorre ao despertar. Um arquivo privado mantém o registro do ajuste entre reinicializações automáticas do serviço. O ganho real de frequência e FPS varia.

Consulte `journalctl -b -u pnsense-gpu.service`. A ferramenta `pnsense-gpu --check` instalada em libexec mostra a política da CPU, os limites RAPL disponíveis, o ajuste gráfico e a potência da GPU quando disponível, mas pode despertar a GPU. Para manter os perfis térmicos sem o ajuste da GPU e a preferência adaptativa da CPU, execute `sudo systemctl mask --now pnsense-gpu.service`. Para reativar, remova a máscara com `systemctl unmask` e inicie o serviço.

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

Não foi identificado overclock direto da CPU nessas rotinas. O comportamento interno do firmware e a política do Windows em execução permanecem sem validação.

### Como o NitroSense aplica o perfil

Análise estática do pacote 5.2.84 para o ANV15-51. As referências REA abaixo usam os primeiros oito dígitos de cada identificador de evidência.

1. **Modo térmico.** No fluxo de troca da interface, `CheckFanControl` consulta o perfil de ventilação do cenário e a interface pede WhisperMode para Quiet e Eco. Performance corresponde a Extreme (4). O botão Turbo tem um caminho separado que pode solicitar Max. A interface também prevê uma via HID condicionada a `oc_profile`. A configuração do modelo indica `ACDCModeSet=true`, o que não confirma o uso de HID em execução. REA `ev_816b1e5b`, arquivos verificados no `app.asar`, em `main.js` e `dist/widgets/main/main.ce24a9a875916226.js`.
2. **Firmware.** Em `0x140024ef0`, o serviço chama `AcerGamingFunction.SetGamingMiscSetting` em `ROOT\WMI` e, após obter a resposta, espera 30 ms. O valor de Performance coincide com o de [WMID_gaming_set_misc_setting](../drivers/pnsense/src/pnsense.c). Os comandos de comportamento, velocidade e tabela de ventilação e de configuração do perfil têm manipuladores separados. Não há chamada direta a eles em `set_operation_mode`. REA `ev_d4c77cd9`, `ev_cf5bf34b`, `ev_578837a4`.
3. **GPU.** O nível 2 chega à rotina gráfica em `0x1400258d0`. O ajuste do núcleo e da memória depende da placa. Um deslocamento de frequência não define uma potência em watts. REA `ev_121685d2`.
4. **CPU e plano do Windows.** As importações PE identificaram as funções de escrita nos agentes auxiliares. A análise dos argumentos das chamadas diretas a [PowerWriteACValueIndex](https://learn.microsoft.com/en-us/windows/win32/api/powersetting/nf-powersetting-powerwriteacvalueindex) e sua variante DC encontrou 21 locais em `AcerQAAgent.exe` e 12 em `AcerCCAgent.exe`. Os subgrupos eram vídeo, suspensão, bateria e economia de energia. Nenhum usava o grupo do processador (`54533251-82be-4824-96c1-47b60b740d00`). Isso não exclui troca do esquema inteiro, chamadas indiretas ou ações internas do firmware. REA `ev_fd0f4228` e `ev_e5aae60f` para as importações, seguido de inspeção das instruções x64.

### Limites observados no Fedora

Nitro ANV15-51, BIOS V1.60, i5-13420H, RTX 3050 6 GB, kernel 7.3.9-300.fc45, PNSense `6b90a70`, na tomada. Com o GNOME em Desempenho e o firmware em `balanced-performance`, as duas interfaces [powercap](https://docs.kernel.org/power/powercap/powercap.html) de `package-0` estavam habilitadas. Os valores abaixo são leituras locais. Não foram extraídos do Windows.

| Interface em /sys/class/powercap | PL1 | Janela longa | PL2 | Janela curta |
| --- | ---: | ---: | ---: | ---: |
| `intel-rapl:0` | 65 W | 55,968 s | 115 W | 2,44 ms |
| `intel-rapl-mmio:0` | 35 W | 27,984 s | 115 W | 2,44 ms |

Os limites permaneceram estáveis nas dez amostras com RDR2. Os arquivos `energy_uj` exigiam privilégios. A leitura dos limites não identifica qual deles restringiu a CPU. A [Intel descreve Tau](https://cdrdv2-public.intel.com/743844/743844-015.pdf#page=77) como uma constante de média de potência do PL1. Ela não determina quantos segundos a CPU permanecerá em Turbo.

Nessas amostras, a utilização da GPU ficou em 99%, o consumo variou de 50,26 a 56,44 W e o limite efetivo da GPU variou de 51,07 a 59,30 W. O teto de frequência de `policy0` variou de 2.715 a 3.415 MHz. O serviço `nvidia-powerd` estava ativo. O [Dynamic Boost](https://download.nvidia.com/XFree86/Linux-x86_64/615.78.08/README/dynamicboost.html) pode ajustar esse teto conforme a carga. Essas leituras não identificam a causa de cada variação.

### Aplicação no PNSense e validação pendente

- Manter a seleção térmica da Acer, o ajuste NVML por placa e a gestão de potência da NVIDIA. Distinguir no diagnóstico o teto da CPU, a frequência medida, os dois conjuntos de limites e a potência efetiva da GPU. Evitar fixar PL1, PL2, Tau ou `scaling_max_freq` com base nesta amostra.
- Na troca de perfil, comparar o estado das ventoinhas antes e depois. Conferir o resultado da segunda leitura após 30 ms se a confirmação imediata em [sense_set_profile](../src/backend.c) falhar.
- No mesmo notebook físico, registrar Balanced → Performance → Balanced no Windows e no Linux. Usar a mesma cena, resolução de renderização, API, V-Sync, fonte e temperatura inicial. Registrar o esquema ativo e os parâmetros da CPU, ambas as interfaces de potência quando disponíveis, potência do pacote, clocks efetivos, limitações térmicas, GPU, RPM e tempos de quadro. Comparar FPS médio e 1% low em execuções repetidas.
- No Linux, comparar também os dois modos do GNOME, aplicando o perfil Acer por último e confirmando os +100 MHz. Comparar a versão de teste com a anterior, mantendo os demais parâmetros equivalentes. Verificar a restauração ao fechar o jogo e ao retirar a fonte.
