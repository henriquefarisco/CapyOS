# CapyOS 0.12.1+20261202

A versão `0.12.1+20261202` corrige um travamento introduzido na 0.12.0.
A entrega dos pesos da CapyIA em
segundo plano podia disputar o disco criptografado com a sessão interativa e
impedir que a tarefa que detinha o lock voltasse a executar. O kernel protege
as operações do disco contra preempção enquanto detêm o lock e intercala o
trabalho da CapyIA a cada bloco do CapyFS.

A instalação e a atualização A/B usam a mesma origem HTTPS autenticada dos
pesos do FunctionGemma. Os pesos verificados ficam no volume criptografado
para uso offline. A CapyIA continua usando o catálogo do CapyAI 0.3.0 e o
índice assinado mantém o artefato de módulo compatível 0.2.2.
