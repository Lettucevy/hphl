# Referência da API C do Runtime HP-HL

> **Gerado automaticamente** a partir de `compiler/src/runtime/*/*.c` pelo
> `tools/gen_runtime_doc.py`. Não edite manualmente; execute novamente o
> script após modificar o runtime.

Total: **418** funções `hphl_*`.

Consulte também: [Biblioteca Padrão](index.md) (funções integradas do HP-HL).

## Subsistema `libc` (libm C99, chamada direta)

### fmin

```c
double fmin(double x, double y);
```

Função da biblioteca matemática C99, utilizada diretamente pelo builtin `min(float, float)`.

_Origem: `libm`_

### fmax

```c
double fmax(double x, double y);
```

Função da biblioteca matemática C99, utilizada diretamente pelo builtin `max(float, float)`.

_Origem: `libm`_

## Subsistema `alloc`

### hphl_arena_alloc

```c
void* hphl_arena_alloc(void** arena, size_t n);
```

Aloca um bloco contíguo de `n` bytes na arena de ponteiro linear (bump-pointer) sem sobrecarga de GC por objeto.

_Origem: `compiler/src/runtime/alloc/alloc.c:18`_

### hphl_arena_free_all

```c
void hphl_arena_free_all(void* arena);
```

Libera toda a memória alocada na arena especificada em uma única operação de tempo constante.

_Origem: `compiler/src/runtime/alloc/alloc.c:35`_

### hphl_arena_reset

```c
void hphl_arena_reset(void** arena);
```

Reinicia o ponteiro de alocação da arena para o início do buffer, invalidando alocações anteriores sem desmapear páginas da memória.

_Origem: `compiler/src/runtime/alloc/alloc.c:47`_

### hphl_in_scratch

```c
int hphl_in_scratch(void);
```

Função de execução do runtime HP-HL: `hphl_in_scratch`.

_Origem: `compiler/src/runtime/alloc/alloc.c:200`_

### hphl_is_scratch_ptr

```c
int hphl_is_scratch_ptr(void* p);
```

Função de execução do runtime HP-HL: `hphl_is_scratch_ptr`.

_Origem: `compiler/src/runtime/alloc/alloc.c:218`_

### hphl_llvm_arena_alloc

```c
void* hphl_llvm_arena_alloc(size_t n);
```

Função de execução do runtime HP-HL: `hphl_llvm_arena_alloc`.

_Origem: `compiler/src/runtime/alloc/alloc.c:171`_

### hphl_llvm_arena_reset

```c
void hphl_llvm_arena_reset(void* save_ptr);
```

Função de execução do runtime HP-HL: `hphl_llvm_arena_reset`.

_Origem: `compiler/src/runtime/alloc/alloc.c:186`_

### hphl_llvm_arena_save

```c
void* hphl_llvm_arena_save(void);
```

Função de execução do runtime HP-HL: `hphl_llvm_arena_save`.

_Origem: `compiler/src/runtime/alloc/alloc.c:164`_

### hphl_pool_alloc

```c
void* hphl_pool_alloc(size_t n);
```

Aloca um bloco de memória de tamanho fixo a partir do alocador de pool seguro para threads.

_Origem: `compiler/src/runtime/alloc/alloc.c:79`_

### hphl_pool_free

```c
void hphl_pool_free(void* p, size_t n);
```

Devolve um bloco previamente alocado ao alocador de pool de memória.

_Origem: `compiler/src/runtime/alloc/alloc.c:118`_

### hphl_scratch_alloc

```c
void* hphl_scratch_alloc(size_t n);
```

Função de execução do runtime HP-HL: `hphl_scratch_alloc`.

_Origem: `compiler/src/runtime/alloc/alloc.c:214`_

### hphl_scratch_mark

```c
void* hphl_scratch_mark(void);
```

Função de execução do runtime HP-HL: `hphl_scratch_mark`.

_Origem: `compiler/src/runtime/alloc/alloc.c:204`_

### hphl_scratch_reset

```c
void hphl_scratch_reset(void* old_ptr);
```

Função de execução do runtime HP-HL: `hphl_scratch_reset`.

_Origem: `compiler/src/runtime/alloc/alloc.c:209`_

## Subsistema `collections`

### hphl_array_check

```c
void hphl_array_check(long long index, long long len);
```

Função de execução do runtime HP-HL: `hphl_array_check`.

_Origem: `compiler/src/runtime/collections/collections.c:269`_

### hphl_join

```c
char* hphl_join(void* listHandle, const char* sep);
```

Concatena todos os elementos de texto de uma lista dinâmica em uma única string separada pelo delimitador fornecido.

_Origem: `compiler/src/runtime/collections/collections.c:181`_

### hphl_list_add_f

```c
void hphl_list_add_f(void* p, double v);
```

Adiciona um valor de ponto flutuante de 64 bits ao final de uma lista dinâmica.

_Origem: `compiler/src/runtime/collections/collections.c:140`_

### hphl_list_add_i

```c
void hphl_list_add_i(void* p, long long v);
```

Adiciona um valor inteiro com sinal de 64 bits ao final de uma lista dinâmica.

_Origem: `compiler/src/runtime/collections/collections.c:113`_

### hphl_list_check

```c
void hphl_list_check(long long index, void* p);
```

Valida se o índice fornecido está dentro dos limites da lista dinâmica, disparando pânico de execução se estiver fora do intervalo.

_Origem: `compiler/src/runtime/collections/collections.c:252`_

### hphl_list_data

```c
void* hphl_list_data(void* p);
```

Retorna o ponteiro de memória bruta para o buffer de armazenamento de elementos da lista dinâmica, ou NULL se vazia.

_Origem: `compiler/src/runtime/collections/collections.c:217`_

### hphl_list_free

```c
void hphl_list_free(void* p);
```

Desaloca a memória utilizada pela lista dinâmica e libera seus buffers internos de armazenamento.

_Origem: `compiler/src/runtime/collections/collections.c:76`_

### hphl_list_len

```c
long long hphl_list_len(void* p);
```

Retorna o número de elementos atualmente armazenados na lista dinâmica.

_Origem: `compiler/src/runtime/collections/collections.c:214`_

### hphl_list_new

```c
void* hphl_list_new(void);
```

Aloca e inicializa uma nova lista dinâmica vazia com a capacidade inicial padrão.

_Origem: `compiler/src/runtime/collections/collections.c:42`_

### hphl_list_new_elem

```c
void* hphl_list_new_elem(long long elemSize, long long scan);
```

Função de execução do runtime HP-HL: `hphl_list_new_elem`.

_Origem: `compiler/src/runtime/collections/collections.c:27`_

### hphl_list_pop

```c
long long hphl_list_pop(void* p);
```

Função de execução do runtime HP-HL: `hphl_list_pop`.

_Origem: `compiler/src/runtime/collections/collections.c:169`_

### hphl_list_slice

```c
void* hphl_list_slice(void* p, long long from, long long count, long long elemSize);
```

Cria uma nova fatia rasa (shallow copy) da lista a partir do índice `from` contendo `count` elementos.

_Origem: `compiler/src/runtime/collections/collections.c:221`_

### hphl_list_with_cap

```c
void* hphl_list_with_cap(long long n);
```

Aloca e inicializa uma nova lista dinâmica com capacidade inicial pré-alocada `n`, evitando realocações durante inserções.

_Origem: `compiler/src/runtime/collections/collections.c:72`_

### hphl_list_with_cap_elem

```c
void* hphl_list_with_cap_elem(long long n, long long elemSize, long long scan);
```

Função de execução do runtime HP-HL: `hphl_list_with_cap_elem`.

_Origem: `compiler/src/runtime/collections/collections.c:47`_

### hphl_map_clear

```c
void hphl_map_clear(void *p);
```

Remove todas as entradas de chave e valor do mapa hash.

_Origem: `compiler/src/runtime/collections/collections.c:541`_

### hphl_map_contains

```c
long long hphl_map_contains(void *p, long long k);
```

Retorna 1 se o mapa hash contiver uma entrada para a chave especificada, ou 0 caso contrário.

_Origem: `compiler/src/runtime/collections/collections.c:520`_

### hphl_map_free

```c
void hphl_map_free(void *p);
```

Desaloca o mapa hash e libera toda a memória interna dos buckets.

_Origem: `compiler/src/runtime/collections/collections.c:357`_

### hphl_map_get

```c
long long hphl_map_get(void *p, long long k);
```

Recupera o valor associado à chave especificada, ou 0 caso ela não esteja presente.

_Origem: `compiler/src/runtime/collections/collections.c:511`_

### hphl_map_len

```c
long long hphl_map_len(void *p);
```

Retorna o número de pares chave-valor atualmente armazenados no mapa hash.

_Origem: `compiler/src/runtime/collections/collections.c:548`_

### hphl_map_new

```c
void* hphl_map_new(long long keyKind);
```

Aloca e inicializa um novo mapa hash vazio configurado para o tipo de chave especificado usando sondagem quadrática.

_Origem: `compiler/src/runtime/collections/collections.c:342`_

### hphl_map_put

```c
void hphl_map_put(void *p, long long k, long long v);
```

Insere ou atualiza um mapeamento de chave e valor no mapa hash.

_Origem: `compiler/src/runtime/collections/collections.c:485`_

### hphl_map_remove

```c
long long hphl_map_remove(void *p, long long k);
```

Remove o mapeamento de chave e valor da chave especificada no mapa hash.

_Origem: `compiler/src/runtime/collections/collections.c:528`_

### hphl_write_lines

```c
int64_t hphl_write_lines(const char* path, void* listHandle);
```

Escreve cada string da lista dinâmica fornecida como uma linha separada no caminho de arquivo especificado.

_Origem: `compiler/src/runtime/collections/collections.c:201`_

## Subsistema `concurrency`

### hphl_active_worker_pool_size

```c
int hphl_active_worker_pool_size(void);
```

Função de execução do runtime HP-HL: `hphl_active_worker_pool_size`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:574`_

### hphl_atomic_add_i64

```c
long long hphl_atomic_add_i64(volatile long long* p, long long delta);
```

Adiciona atomicamente um inteiro de 64 bits ao endereço de memória de destino e retorna o valor anterior.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1010`_

### hphl_atomic_cas_bool

```c
long long hphl_atomic_cas_bool(volatile long long* p, long long expected, long long desired);
```

Função de execução do runtime HP-HL: `hphl_atomic_cas_bool`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1023`_

### hphl_atomic_cas_i64

```c
long long hphl_atomic_cas_i64(volatile long long* p, long long expected, long long desired);
```

Compara atomicamente o valor no endereço de destino com o esperado, substituindo-o pelo desejado se forem iguais (compare-and-swap).

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1018`_

### hphl_atomic_load_i64

```c
long long hphl_atomic_load_i64(volatile long long* p);
```

Lê e retorna atomicamente um inteiro de 64 bits do endereço de memória de destino com ordenação de memória acquire.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1002`_

### hphl_atomic_store_i64

```c
void hphl_atomic_store_i64(volatile long long* p, long long v);
```

Armazena atomicamente um valor inteiro de 64 bits no endereço de memória de destino com ordenação de memória release.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1006`_

### hphl_atomic_sub_i64

```c
long long hphl_atomic_sub_i64(volatile long long* p, long long delta);
```

Subtrai atomicamente um inteiro de 64 bits do endereço de memória de destino e retorna o valor anterior.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1014`_

### hphl_barrier_destroy

```c
void hphl_barrier_destroy(void* p);
```

Destrói uma barreira de sincronização de threads e libera os recursos subjacentes do sistema operacional.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1125`_

### hphl_barrier_new

```c
void* hphl_barrier_new(long long n);
```

Inicializa uma barreira de sincronização configurada para um número fixo de threads participantes.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1096`_

### hphl_barrier_wait

```c
void hphl_barrier_wait(void* p);
```

Bloqueia a thread chamadora até que todas as threads participantes alcancem a barreira de sincronização.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1109`_

### hphl_cancel_task

```c
void hphl_cancel_task(void* t);
```

Solicita o cancelamento cooperativo de uma tarefa em segundo plano ativando seu sinalizador de cancelamento.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:550`_

### hphl_channel_new

```c
void* hphl_channel_new(long long cap);
```

Cria um novo canal de passagem de mensagens tipado e seguro para threads com buffer circular sem travas.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:778`_

### hphl_channel_receive

```c
long long hphl_channel_receive(void* p);
```

Recebe e desenfileira um elemento de mensagem do canal, bloqueando se o canal estiver vazio.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:849`_

### hphl_channel_send

```c
void hphl_channel_send(void* p, long long v);
```

Enfileira um elemento de mensagem no canal e notifica threads leitoras em espera.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:796`_

### hphl_condvar_broadcast

```c
void hphl_condvar_broadcast(void* cv);
```

Acorda todas as threads atualmente em espera na variável de condição especificada.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:979`_

### hphl_condvar_destroy

```c
void hphl_condvar_destroy(void* cv);
```

Destrói a variável de condição e libera os recursos associados do sistema operacional.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:988`_

### hphl_condvar_new

```c
void* hphl_condvar_new(void);
```

Aloca e inicializa uma nova variável de condição.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:934`_

### hphl_condvar_signal

```c
void hphl_condvar_signal(void* cv);
```

Acorda pelo menos uma thread atualmente em espera na variável de condição especificada.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:970`_

### hphl_condvar_wait

```c
void hphl_condvar_wait(void* cv, void* mutex);
```

Libera atomicamente o mutex associado e suspende a execução da thread até receber sinal.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:956`_

### hphl_current_task_fn

```c
const void* hphl_current_task_fn(void);
```

Função de execução do runtime HP-HL: `hphl_current_task_fn`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:585`_

### hphl_current_task_id

```c
unsigned long long hphl_current_task_id(void);
```

Função de execução do runtime HP-HL: `hphl_current_task_id`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:578`_

### hphl_current_worker_id

```c
int hphl_current_worker_id(void);
```

Função de execução do runtime HP-HL: `hphl_current_worker_id`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:569`_

### hphl_event_destroy

```c
void hphl_event_destroy(void* p);
```

Destrói o manipulador de evento de sincronização e libera os recursos do kernel.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1082`_

### hphl_event_new

```c
void* hphl_event_new(void);
```

Cria um evento de sincronização manual ou de redefinição automática.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1060`_

### hphl_event_reset

```c
void hphl_event_reset(void* p);
```

Redefine o evento de sincronização para o estado não sinalizado.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1078`_

### hphl_event_set

```c
void hphl_event_set(void* p);
```

Define o evento para o estado sinalizado, desbloqueando threads em espera.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1074`_

### hphl_event_wait

```c
void hphl_event_wait(void* p);
```

Aguarda até que o evento de sincronização seja sinalizado.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1070`_

### hphl_join_tasks

```c
void hphl_join_tasks(void);
```

Aguarda a conclusão de todas as tarefas ativas do pool de threads antes de prosseguir.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:660`_

### hphl_lock_begin

```c
void hphl_lock_begin(void* obj);
```

Entra em uma seção crítica reentrante (lock).

_Origem: `compiler/src/runtime/concurrency/concurrency.c:23`_

### hphl_lock_end

```c
void hphl_lock_end(void* obj);
```

Sai de uma seção crítica reentrante (unlock).

_Origem: `compiler/src/runtime/concurrency/concurrency.c:42`_

### hphl_mutex_destroy

```c
void hphl_mutex_destroy(void* p);
```

Destrói um bloqueio de exclusão mútua (mutex) e libera os manipuladores do kernel subjacentes.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:915`_

### hphl_mutex_lock

```c
void hphl_mutex_lock(void* p);
```

Adquire bloqueio exclusivo no mutex, bloqueando se estiver atualmente travado por outra thread.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:899`_

### hphl_mutex_new

```c
void* hphl_mutex_new(void);
```

Aloca e inicializa um novo mutex recursivo.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:876`_

### hphl_mutex_unlock

```c
void hphl_mutex_unlock(void* p);
```

Libera o bloqueio exclusivo no mutex especificado.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:907`_

### hphl_pending_task_count

```c
int hphl_pending_task_count(void);
```

Função de execução do runtime HP-HL: `hphl_pending_task_count`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:592`_

### hphl_region_begin

```c
void hphl_region_begin(void);
```

Abre o limite de uma região estruturada paralela.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:690`_

### hphl_region_join

```c
void hphl_region_join(void);
```

Sincroniza e aguarda a conclusão de todas as tarefas dentro do escopo da região paralela atual.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:715`_

### hphl_semaphore_destroy

```c
void hphl_semaphore_destroy(void* p);
```

Destrói um semáforo contador e libera os recursos do sistema operacional.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1054`_

### hphl_semaphore_new

```c
void* hphl_semaphore_new(long long n);
```

Cria um semáforo contador com a contagem inicial e máxima especificadas.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1036`_

### hphl_semaphore_signal

```c
void hphl_semaphore_signal(void* p);
```

Incrementa o valor do semáforo contador, acordando threads em espera.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1050`_

### hphl_semaphore_wait

```c
void hphl_semaphore_wait(void* p);
```

Decrementa o valor do semáforo contador, bloqueando se a contagem for zero.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1046`_

### hphl_sleep_us

```c
int64_t hphl_sleep_us(int64_t us);
```

Função de execução do runtime HP-HL: `hphl_sleep_us`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1281`_

### hphl_spawn_task_ex

```c
void* hphl_spawn_task_ex(void (*fn)(void* env, void* res), void* env);
```

Enfileira uma nova tarefa na fila de work-stealing do pool de threads com ambiente de execução e armazenamento de retorno.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:440`_

### hphl_task_complete_async

```c
void hphl_task_complete_async(void* task, int64_t result);
```

Função de execução do runtime HP-HL: `hphl_task_complete_async`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:528`_

### hphl_task_create_async

```c
void* hphl_task_create_async(void);
```

Função de execução do runtime HP-HL: `hphl_task_create_async`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:500`_

### hphl_task_iscancelled

```c
long long hphl_task_iscancelled(void);
```

Verifica se o cancelamento foi solicitado para a tarefa em execução no momento.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:555`_

### hphl_thread_get_affinity

```c
int64_t hphl_thread_get_affinity(void);
```

Função de execução do runtime HP-HL: `hphl_thread_get_affinity`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1245`_

### hphl_thread_get_priority

```c
int64_t hphl_thread_get_priority(void);
```

Função de execução do runtime HP-HL: `hphl_thread_get_priority`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1273`_

### hphl_thread_id

```c
int64_t hphl_thread_id(void);
```

Função de execução do runtime HP-HL: `hphl_thread_id`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1220`_

### hphl_thread_set_affinity

```c
int64_t hphl_thread_set_affinity(int64_t mask);
```

Função de execução do runtime HP-HL: `hphl_thread_set_affinity`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1228`_

### hphl_thread_set_priority

```c
int64_t hphl_thread_set_priority(int64_t prio);
```

Função de execução do runtime HP-HL: `hphl_thread_set_priority`.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1255`_

### hphl_track_barrier

```c
void hphl_track_barrier(void* p);
```

Registra uma barreira no sistema de rastreamento de vazamentos de recursos do runtime.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1206`_

### hphl_track_event

```c
void hphl_track_event(void* p);
```

Registra um evento no sistema de rastreamento de vazamentos de recursos do runtime.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1205`_

### hphl_track_semaphore

```c
void hphl_track_semaphore(void* p);
```

Registra um semáforo no sistema de rastreamento de vazamentos de recursos do runtime.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1204`_

### hphl_untrack_barrier

```c
void hphl_untrack_barrier(void* p);
```

Remove uma barreira do registro de detecção de vazamentos do runtime.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1209`_

### hphl_untrack_event

```c
void hphl_untrack_event(void* p);
```

Remove um evento do registro de detecção de vazamentos do runtime.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1208`_

### hphl_untrack_semaphore

```c
void hphl_untrack_semaphore(void* p);
```

Remove um semáforo do registro de detecção de vazamentos do runtime.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:1207`_

### hphl_wait_task

```c
long long hphl_wait_task(HphlTask* t);
```

Bloqueia até que a tarefa especificada termine, auxiliando na execução da fila de tarefas durante a espera.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:601`_

### hphl_worker_count

```c
long long hphl_worker_count(void);
```

Retorna o número atual de threads trabalhadoras ativas no pool de threads do runtime.

_Origem: `compiler/src/runtime/concurrency/concurrency.c:563`_

## Subsistema `core`

### hphl_abort

```c
void hphl_abort(void);
```

Interrompe a execução do processo imediatamente com diagnóstico de erro e código de terminação anormal.

_Origem: `compiler/src/runtime/core/core.c:497`_

### hphl_abs_f64

```c
double hphl_abs_f64(double v);
```

Retorna o valor absoluto de um número de ponto flutuante de 64 bits.

_Origem: `compiler/src/runtime/core/core.c:821`_

### hphl_abs_i64

```c
int64_t hphl_abs_i64(int64_t v);
```

Retorna o valor absoluto de um inteiro com sinal de 64 bits.

_Origem: `compiler/src/runtime/core/core.c:822`_

### hphl_acos

```c
double hphl_acos(double v);
```

Calcula o arco cosseno principal de um valor de ponto flutuante em radianos.

_Origem: `compiler/src/runtime/core/core.c:813`_

### hphl_append_file

```c
int64_t hphl_append_file(const char* path, const char* content);
```

Acrescenta dados de texto ao final do arquivo no caminho especificado.

_Origem: `compiler/src/runtime/core/core.c:220`_

### hphl_args

```c
void* hphl_args(void);
```

Retorna uma lista dinâmica contendo os argumentos de linha de comando passados ao programa.

_Origem: `compiler/src/runtime/core/core.c:468`_

### hphl_asin

```c
double hphl_asin(double v);
```

Calcula o arco seno principal de um valor de ponto flutuante em radianos.

_Origem: `compiler/src/runtime/core/core.c:812`_

### hphl_assert

```c
void hphl_assert(long long cond, const char* msg);
```

Avalia uma condição booleana e dispara pânico de asserção em tempo de execução se for falsa.

_Origem: `compiler/src/runtime/core/core.c:2477`_

### hphl_async_yield

```c
void hphl_async_yield(void);
```

Cede cooperativamente a execução da corrotina ou tarefa atual permitindo o escalonamento de outras tarefas.

_Origem: `compiler/src/runtime/core/core.c:99`_

### hphl_atan

```c
double hphl_atan(double v);
```

Calcula o arco tangente principal de um valor de ponto flutuante em radianos.

_Origem: `compiler/src/runtime/core/core.c:814`_

### hphl_atan2

```c
double hphl_atan2(double y, double x);
```

Calcula o arco tangente de y/x utilizando os sinais dos argumentos para determinar o quadrante correto.

_Origem: `compiler/src/runtime/core/core.c:815`_

### hphl_bounds_check

```c
void hphl_bounds_check(long long index, long long size);
```

Valida se um índice de array ou buffer está dentro dos limites válidos [0, tamanho - 1].

_Origem: `compiler/src/runtime/core/core.c:2349`_

### hphl_box_i64

```c
void* hphl_box_i64(long long v);
```

Empacota (box) um inteiro primitivo de 64 bits em um objeto gerenciado alocado no heap.

_Origem: `compiler/src/runtime/core/core.c:2606`_

### hphl_clock_monotonic_ns

```c
int64_t hphl_clock_monotonic_ns(void);
```

Função de execução do runtime HP-HL: `hphl_clock_monotonic_ns`.

_Origem: `compiler/src/runtime/core/core.c:561`_

### hphl_clock_ns

```c
int64_t hphl_clock_ns(void);
```

Retorna o tempo monotônico atual de alta resolução em nanossegundos.

_Origem: `compiler/src/runtime/core/core.c:824`_

### hphl_coop_run

```c
void hphl_coop_run(void);
```

Executa o laço do escalonador cooperativo até que todas as tarefas agendadas terminem.

_Origem: `compiler/src/runtime/core/core.c:63`_

### hphl_coop_spawn

```c
void* hphl_coop_spawn(void (*fn)(void*, void*), void* env, void* res);
```

Cria e agenda uma nova tarefa leve cooperativa com o contexto de ambiente especificado.

_Origem: `compiler/src/runtime/core/core.c:51`_

### hphl_cos

```c
double hphl_cos(double v);
```

Calcula o cosseno de um ângulo fornecido em radianos.

_Origem: `compiler/src/runtime/core/core.c:809`_

### hphl_cpu_count

```c
int64_t hphl_cpu_count(void);
```

Função de execução do runtime HP-HL: `hphl_cpu_count`.

_Origem: `compiler/src/runtime/core/core.c:565`_

### hphl_crash_handler

```c
LONG WINAPI hphl_crash_handler(EXCEPTION_POINTERS* ep);
```

Manipulador global de falhas do sistema operacional que gera diagnósticos de pilha em falhas fatais.

_Origem: `compiler/src/runtime/core/core.c:2005`_

### hphl_dir_exists

```c
int64_t hphl_dir_exists(const char* path);
```

Função de execução do runtime HP-HL: `hphl_dir_exists`.

_Origem: `compiler/src/runtime/core/core.c:247`_

### hphl_divide_by_zero

```c
void hphl_divide_by_zero(void);
```

Dispara diagnóstico de pânico em tempo de execução quando ocorre uma divisão por zero.

_Origem: `compiler/src/runtime/core/core.c:2393`_

### hphl_env_var

```c
char* hphl_env_var(const char* name);
```

Obtém o valor de uma variável de ambiente como string, ou retorna string vazia caso não definida.

_Origem: `compiler/src/runtime/core/core.c:456`_

### hphl_err_clear_location

```c
void hphl_err_clear_location(void);
```

Função de execução do runtime HP-HL: `hphl_err_clear_location`.

_Origem: `compiler/src/runtime/core/core.c:2433`_

### hphl_err_register

```c
void hphl_err_register(const char* file, int* lineSlot);
```

Função de execução do runtime HP-HL: `hphl_err_register`.

_Origem: `compiler/src/runtime/core/core.c:2423`_

### hphl_err_set_location

```c
void hphl_err_set_location(const char* file, int line);
```

Função de execução do runtime HP-HL: `hphl_err_set_location`.

_Origem: `compiler/src/runtime/core/core.c:2428`_

### hphl_err_where

```c
const char* hphl_err_where(void);
```

Função de execução do runtime HP-HL: `hphl_err_where`.

_Origem: `compiler/src/runtime/core/core.c:2437`_

### hphl_exc_begin

```c
int hphl_exc_begin(void* rec);
```

Inicializa um registro de quadro de exceção estruturada antes de entrar em um bloco try protegido.

_Origem: `compiler/src/runtime/core/core.c:2578`_

### hphl_exc_end

```c
void hphl_exc_end(void* p);
```

Desfaz e encerra o quadro de manipulador de exceção do topo ao sair de um bloco try.

_Origem: `compiler/src/runtime/core/core.c:2524`_

### hphl_exc_free

```c
void hphl_exc_free(void* p);
```

Desaloca um objeto de encapsulamento de exceção ativo.

_Origem: `compiler/src/runtime/core/core.c:2516`_

### hphl_exc_new

```c
void* hphl_exc_new(void);
```

Aloca uma nova estrutura de exceção.

_Origem: `compiler/src/runtime/core/core.c:2507`_

### hphl_exc_payload

```c
void* hphl_exc_payload(void* p);
```

Extrai o ponteiro do objeto de payload associado a uma exceção em andamento.

_Origem: `compiler/src/runtime/core/core.c:2529`_

### hphl_exc_push

```c
void hphl_exc_push(void* p);
```

Empilha um quadro de pouso (landing pad) de exceção na pilha local da thread.

_Origem: `compiler/src/runtime/core/core.c:2518`_

### hphl_exc_restore

```c
void hphl_exc_restore(void* rec);
```

Restaura os registradores e a pilha da CPU para retomar a execução no bloco catch correspondente.

_Origem: `compiler/src/runtime/core/core.c:2582`_

### hphl_exe_icon

```c
void* hphl_exe_icon(void);
```

Função de execução do runtime HP-HL: `hphl_exe_icon`.

_Origem: `compiler/src/runtime/core/core.c:577`_

### hphl_exit_prog

```c
int64_t hphl_exit_prog(int64_t code);
```

Encerra o programa normalmente e retorna o código de saída especificado ao sistema operacional.

_Origem: `compiler/src/runtime/core/core.c:463`_

### hphl_exp

```c
double hphl_exp(double v);
```

Calcula a constante de Euler e elevada à potência fornecida (e^x).

_Origem: `compiler/src/runtime/core/core.c:818`_

### hphl_exp2

```c
double hphl_exp2(double v);
```

Calcula 2 elevado à potência fornecida (2^x).

_Origem: `compiler/src/runtime/core/core.c:819`_

### hphl_file_exists

```c
int64_t hphl_file_exists(const char* path);
```

Retorna 1 se um arquivo ou diretório existir no caminho especificado, ou 0 caso contrário.

_Origem: `compiler/src/runtime/core/core.c:227`_

### hphl_file_hash

```c
int64_t hphl_file_hash(const char* path);
```

Função de execução do runtime HP-HL: `hphl_file_hash`.

_Origem: `compiler/src/runtime/core/core.c:268`_

### hphl_float_overflow_check

```c
void hphl_float_overflow_check(double* v);
```

Verifica se um valor de ponto flutuante não é infinito nem NaN, disparando erro de overflow se for inválido.

_Origem: `compiler/src/runtime/core/core.c:2379`_

### hphl_format_date

```c
char* hphl_format_date(int64_t epoch, const char* fmt);
```

Formata um carimbo de data/hora (timestamp Unix) em string de acordo com o especificador de formato.

_Origem: `compiler/src/runtime/core/core.c:413`_

### hphl_gas_str

```c
char* hphl_gas_str(const char* raw);
```

Normaliza um literal de string do assembly/runtime em uma string gerenciada do HP-HL.

_Origem: `compiler/src/runtime/core/core.c:135`_

### hphl_init_args

```c
void hphl_init_args(int argc, char** argv);
```

Armazena os argumentos argc e argv da linha de comando no armazenamento global do runtime.

_Origem: `compiler/src/runtime/core/core.c:6`_

### hphl_install_crash_handler

```c
void hphl_install_crash_handler(void);
```

Instala manipuladores de exceções de hardware do sistema operacional para relatar falhas fatais.

_Origem: `compiler/src/runtime/core/core.c:2281`_

### hphl_json_get

```c
char* hphl_json_get(const char* root, const char* path);
```

Recupera o valor de uma propriedade JSON pelo caminho da chave em um documento JSON.

_Origem: `compiler/src/runtime/core/core.c:379`_

### hphl_json_parse

```c
char* hphl_json_parse(const char* s);
```

Analisa sintaticamente uma string JSON em uma árvore de documento na memória.

_Origem: `compiler/src/runtime/core/core.c:377`_

### hphl_json_set

```c
char* hphl_json_set(const char* root, const char* path, const char* value);
```

Define ou atualiza o valor de uma propriedade no caminho especificado em um documento JSON.

_Origem: `compiler/src/runtime/core/core.c:398`_

### hphl_json_stringify

```c
char* hphl_json_stringify(const char* s);
```

Serializa uma estrutura de documento JSON da memória em uma string formatada.

_Origem: `compiler/src/runtime/core/core.c:378`_

### hphl_list_dir

```c
void* hphl_list_dir(const char* path);
```

Retorna uma lista dinâmica com os nomes dos arquivos e diretórios localizados na pasta especificada.

_Origem: `compiler/src/runtime/core/core.c:319`_

### hphl_log

```c
double hphl_log(double v);
```

Calcula o logaritmo natural (base e) de um número de ponto flutuante.

_Origem: `compiler/src/runtime/core/core.c:816`_

### hphl_log2

```c
double hphl_log2(double v);
```

Calcula o logaritmo binário (base 2) de um número de ponto flutuante.

_Origem: `compiler/src/runtime/core/core.c:817`_

### hphl_match_fail

```c
void hphl_match_fail(void);
```

Dispara pânico de exaustão de pattern matching em tempo de execução quando nenhum padrão coincide.

_Origem: `compiler/src/runtime/core/core.c:2405`_

### hphl_mkdir

```c
int64_t hphl_mkdir(const char* path);
```

Cria um novo diretório no caminho de sistema de arquivos especificado, retornando 1 em caso de sucesso ou 0 em caso de falha.

_Origem: `compiler/src/runtime/core/core.c:312`_

### hphl_now

```c
int64_t hphl_now(void);
```

Retorna o carimbo de data/hora atual da época Unix em segundos.

_Origem: `compiler/src/runtime/core/core.c:505`_

### hphl_now_ms

```c
int64_t hphl_now_ms(void);
```

Retorna o carimbo de data/hora atual da época Unix em milissegundos.

_Origem: `compiler/src/runtime/core/core.c:509`_

### hphl_now_ns

```c
int64_t hphl_now_ns(void);
```

Função de execução do runtime HP-HL: `hphl_now_ns`.

_Origem: `compiler/src/runtime/core/core.c:541`_

### hphl_now_us

```c
int64_t hphl_now_us(void);
```

Retorna o carimbo de data/hora atual da época Unix em microssegundos.

_Origem: `compiler/src/runtime/core/core.c:522`_

### hphl_os_name

```c
char* hphl_os_name(void);
```

Função de execução do runtime HP-HL: `hphl_os_name`.

_Origem: `compiler/src/runtime/core/core.c:595`_

### hphl_overflow_check

```c
void hphl_overflow_check(long long v, long long min, long long max);
```

Valida se um inteiro de 64 bits está dentro dos limites [min, max], disparando erro de overflow se violado.

_Origem: `compiler/src/runtime/core/core.c:2364`_

### hphl_panic

```c
void hphl_panic(const char* msg);
```

Interrompe imediatamente a execução do programa e imprime uma mensagem de pânico no stderr.

_Origem: `compiler/src/runtime/core/core.c:2448`_

### hphl_parse_date

```c
int64_t hphl_parse_date(const char* s, const char* fmt);
```

Analisa uma string de data formatada usando o padrão especificado e retorna o timestamp Unix em segundos.

_Origem: `compiler/src/runtime/core/core.c:426`_

### hphl_path_base

```c
char* hphl_path_base(const char* p);
```

Função de execução do runtime HP-HL: `hphl_path_base`.

_Origem: `compiler/src/runtime/core/core.c:730`_

### hphl_path_dir

```c
char* hphl_path_dir(const char* p);
```

Função de execução do runtime HP-HL: `hphl_path_dir`.

_Origem: `compiler/src/runtime/core/core.c:694`_

### hphl_path_ext

```c
char* hphl_path_ext(const char* p);
```

Função de execução do runtime HP-HL: `hphl_path_ext`.

_Origem: `compiler/src/runtime/core/core.c:751`_

### hphl_path_is_abs

```c
int64_t hphl_path_is_abs(const char* p);
```

Função de execução do runtime HP-HL: `hphl_path_is_abs`.

_Origem: `compiler/src/runtime/core/core.c:777`_

### hphl_path_join

```c
char* hphl_path_join(const char* a, const char* b);
```

Função de execução do runtime HP-HL: `hphl_path_join`.

_Origem: `compiler/src/runtime/core/core.c:657`_

### hphl_path_normalize

```c
char* hphl_path_normalize(const char* p);
```

Função de execução do runtime HP-HL: `hphl_path_normalize`.

_Origem: `compiler/src/runtime/core/core.c:623`_

### hphl_path_sep

```c
char* hphl_path_sep(void);
```

Função de execução do runtime HP-HL: `hphl_path_sep`.

_Origem: `compiler/src/runtime/core/core.c:611`_

### hphl_pow

```c
double hphl_pow(double b, double e);
```

Calcula a base elevada ao expoente especificado (base^expoente).

_Origem: `compiler/src/runtime/core/core.c:823`_

### hphl_print_bool

```c
void hphl_print_bool(int b);
```

Imprime um valor booleano ('true' ou 'false') na saída padrão.

_Origem: `compiler/src/runtime/core/core.c:2331`_

### hphl_print_char

```c
void hphl_print_char(int c);
```

Imprime um único caractere na saída padrão.

_Origem: `compiler/src/runtime/core/core.c:2336`_

### hphl_print_float

```c
void hphl_print_float(double v);
```

Imprime um número de ponto flutuante de 64 bits formatado na saída padrão.

_Origem: `compiler/src/runtime/core/core.c:2326`_

### hphl_print_int

```c
void hphl_print_int(long long v);
```

Imprime um inteiro com sinal de 64 bits em formato decimal na saída padrão.

_Origem: `compiler/src/runtime/core/core.c:2316`_

### hphl_print_string

```c
void hphl_print_string(const char* s);
```

Imprime uma string terminada em nulo na saída padrão.

_Origem: `compiler/src/runtime/core/core.c:2341`_

### hphl_print_uint

```c
void hphl_print_uint(unsigned long long v);
```

Imprime um inteiro sem sinal de 64 bits em formato decimal na saída padrão.

_Origem: `compiler/src/runtime/core/core.c:2321`_

### hphl_random

```c
double hphl_random(void);
```

Gera um número pseudoaleatório de ponto flutuante uniformemente distribuído no intervalo [0.0, 1.0).

_Origem: `compiler/src/runtime/core/core.c:439`_

### hphl_random_int

```c
int64_t hphl_random_int(int64_t lo, int64_t hi);
```

Gera um número inteiro pseudoaleatório no intervalo [lo, hi] inclusive.

_Origem: `compiler/src/runtime/core/core.c:445`_

### hphl_read_bytes

```c
int64_t hphl_read_bytes(const char* path, void* dst, int64_t cap);
```

Função de execução do runtime HP-HL: `hphl_read_bytes`.

_Origem: `compiler/src/runtime/core/core.c:291`_

### hphl_read_file

```c
char* hphl_read_file(const char* path);
```

Lê todo o conteúdo de um arquivo no caminho especificado para um novo buffer de texto.

_Origem: `compiler/src/runtime/core/core.c:193`_

### hphl_read_line

```c
char* hphl_read_line(void);
```

Lê uma única linha de texto da entrada padrão (stdin) até a nova linha ou EOF.

_Origem: `compiler/src/runtime/core/core.c:161`_

### hphl_read_lines

```c
void* hphl_read_lines(const char* path);
```

Lê todas as linhas do arquivo especificado retornando uma lista dinâmica de strings.

_Origem: `compiler/src/runtime/core/core.c:349`_

### hphl_register_fn_symbols

```c
void hphl_register_fn_symbols(uint64_t count, const void* entries, const char* lang);
```

Função de execução do runtime HP-HL: `hphl_register_fn_symbols`.

_Origem: `compiler/src/runtime/core/core.c:883`_

### hphl_remove_file

```c
int64_t hphl_remove_file(const char* path);
```

Exclui o arquivo no caminho de sistema de arquivos especificado, retornando 1 em caso de sucesso ou 0 em caso de falha.

_Origem: `compiler/src/runtime/core/core.c:258`_

### hphl_reserve_handler_stack

```c
void hphl_reserve_handler_stack(void);
```

Função de execução do runtime HP-HL: `hphl_reserve_handler_stack`.

_Origem: `compiler/src/runtime/core/core.c:2272`_

### hphl_runtime_abi_version

```c
int hphl_runtime_abi_version(void);
```

Retorna o número inteiro da versão da ABI da biblioteca de runtime compilada do HP-HL.

_Origem: `compiler/src/runtime/core/core.c:14`_

### hphl_set_env

```c
int64_t hphl_set_env(const char* name, const char* value);
```

Define ou atualiza uma variável de ambiente no ambiente do processo.

_Origem: `compiler/src/runtime/core/core.c:479`_

### hphl_sin

```c
double hphl_sin(double v);
```

Calcula o seno de um ângulo fornecido em radianos.

_Origem: `compiler/src/runtime/core/core.c:808`_

### hphl_sleep_ms

```c
int64_t hphl_sleep_ms(int64_t ms);
```

Suspende a execução da thread chamadora pela duração especificada em milissegundos.

_Origem: `compiler/src/runtime/core/core.c:450`_

### hphl_stat

```c
char* hphl_stat(const char* path);
```

Retorna metadados sobre um arquivo (tamanho, modo, carimbos de data) como string formatada.

_Origem: `compiler/src/runtime/core/core.c:365`_

### hphl_str_cmp

```c
int64_t hphl_str_cmp(const char* a, const char* b);
```

Compara lexicograficamente duas strings, retornando valor negativo, zero ou positivo.

_Origem: `compiler/src/runtime/core/core.c:849`_

### hphl_str_eq

```c
int64_t hphl_str_eq(const char* a, const char* b);
```

Retorna 1 se ambas as strings tiverem conteúdo idêntico, ou 0 caso contrário.

_Origem: `compiler/src/runtime/core/core.c:842`_

### hphl_str_replace

```c
char* hphl_str_replace(const char* s, const char* from, const char* to);
```

Substitui ocorrências de uma substring por uma string de substituição.

_Origem: `compiler/src/runtime/core/core.c:789`_

### hphl_struct_alloc

```c
void* hphl_struct_alloc(size_t n);
```

Função de execução do runtime HP-HL: `hphl_struct_alloc`.

_Origem: `compiler/src/runtime/core/core.c:2636`_

### hphl_struct_copy

```c
void* hphl_struct_copy(const void* src, size_t n);
```

Aloca memória e realiza uma cópia binária de uma struct de `n` bytes.

_Origem: `compiler/src/runtime/core/core.c:2725`_

### hphl_struct_copy_pod

```c
void* hphl_struct_copy_pod(const void* src, size_t n);
```

Função de execução do runtime HP-HL: `hphl_struct_copy_pod`.

_Origem: `compiler/src/runtime/core/core.c:2800`_

### hphl_struct_restore

```c
void hphl_struct_restore(void* mark);
```

Função de execução do runtime HP-HL: `hphl_struct_restore`.

_Origem: `compiler/src/runtime/core/core.c:2808`_

### hphl_struct_save

```c
void* hphl_struct_save(void);
```

Função de execução do runtime HP-HL: `hphl_struct_save`.

_Origem: `compiler/src/runtime/core/core.c:2804`_

### hphl_tan

```c
double hphl_tan(double v);
```

Calcula a tangente de um ângulo fornecido em radianos.

_Origem: `compiler/src/runtime/core/core.c:810`_

### hphl_tanh

```c
double hphl_tanh(double v);
```

Função de execução do runtime HP-HL: `hphl_tanh`.

_Origem: `compiler/src/runtime/core/core.c:811`_

### hphl_throw

```c
void hphl_throw(void* payload);
```

Lança uma exceção contendo o objeto de payload especificado, iniciando o desenrolamento da pilha (stack unwinding).

_Origem: `compiler/src/runtime/core/core.c:2588`_

### hphl_tls_block

```c
void* hphl_tls_block(void);
```

Retorna o ponteiro base do bloco de armazenamento local da thread atual (TLS).

_Origem: `compiler/src/runtime/core/core.c:2829`_

### hphl_tls_setup

```c
void hphl_tls_setup(int bytes);
```

Aloca e inicializa a área de armazenamento local de thread (TLS) com o tamanho especificado para a thread chamadora.

_Origem: `compiler/src/runtime/core/core.c:2823`_

### hphl_trunc

```c
double hphl_trunc(double v);
```

Trunca um valor de ponto flutuante em direção a zero para o valor inteiro mais próximo.

_Origem: `compiler/src/runtime/core/core.c:820`_

### hphl_unbox_i64

```c
long long hphl_unbox_i64(void* p);
```

Desempacota (unbox) um inteiro de 64 bits de um objeto gerenciado alocado no heap.

_Origem: `compiler/src/runtime/core/core.c:2616`_

### hphl_write_bytes

```c
int64_t hphl_write_bytes(const char* path, const void* src, int64_t count);
```

Função de execução do runtime HP-HL: `hphl_write_bytes`.

_Origem: `compiler/src/runtime/core/core.c:301`_

### hphl_write_file

```c
int64_t hphl_write_file(const char* path, const char* content);
```

Grava o conteúdo de texto em um arquivo no caminho especificado, substituindo qualquer arquivo existente.

_Origem: `compiler/src/runtime/core/core.c:213`_

## Subsistema `debug`

### hphl_dbg_enter

```c
void hphl_dbg_enter(unsigned long long fnId);
```

Notifica o runtime do depurador sobre a entrada em uma função pelo identificador da função.

_Origem: `compiler/src/runtime/debug/debug.c:1228`_

### hphl_dbg_enter_frame

```c
void hphl_dbg_enter_frame(unsigned long long fnId, unsigned long long framePtr);
```

Registra a entrada na função e o ponteiro base do quadro de pilha para o depurador interativo.

_Origem: `compiler/src/runtime/debug/debug.c:1094`_

### hphl_dbg_enter_impl

```c
void hphl_dbg_enter_impl(unsigned long long fnId, unsigned long long rbp);
```

Auxiliar de implementação de baixo nível para rastreamento de entrada em funções no depurador.

_Origem: `compiler/src/runtime/debug/debug.c:1068`_

### hphl_dbg_exc_report

```c
void hphl_dbg_exc_report(int cod, const char* msg);
```

Relata uma exceção não tratada ou condição de falha crítica aos depuradores conectados.

_Origem: `compiler/src/runtime/debug/debug.c:1234`_

### hphl_dbg_leave

```c
void hphl_dbg_leave(void);
```

Notifica o runtime do depurador de que o quadro de execução da função atual está sendo encerrado.

_Origem: `compiler/src/runtime/debug/debug.c:1086`_

### hphl_dbg_trap

```c
void hphl_dbg_trap(long long line);
```

Gancho de interceptação (trap) do depurador acionado ao atingir um breakpoint de linha de código.

_Origem: `compiler/src/runtime/debug/debug.c:1225`_

### hphl_dbg_trap_impl

```c
void hphl_dbg_trap_impl(long long line, unsigned long long rbp);
```

Auxiliar de implementação de baixo nível para traps de depurador e quadros de registradores inspecionáveis.

_Origem: `compiler/src/runtime/debug/debug.c:1018`_

### hphl_vkdebug_attach

```c
int hphl_vkdebug_attach(void* instance);
```

Função de execução do runtime HP-HL: `hphl_vkdebug_attach`.

_Origem: `compiler/src/runtime/debug/vkdebug.c:67`_

### hphl_vkdebug_detach

```c
void hphl_vkdebug_detach(void* instance);
```

Função de execução do runtime HP-HL: `hphl_vkdebug_detach`.

_Origem: `compiler/src/runtime/debug/vkdebug.c:115`_

### hphl_vkdebug_enable

```c
int hphl_vkdebug_enable(void);
```

Função de execução do runtime HP-HL: `hphl_vkdebug_enable`.

_Origem: `compiler/src/runtime/debug/vkdebug.c:133`_

## Subsistema `gc`

### hphl_gc

```c
void hphl_gc(void);
```

Força a execução imediata de um ciclo completo de coleta de lixo (garbage collection).

_Origem: `compiler/src/runtime/gc/gc.c:1841`_

### hphl_gc_add_root

```c
void hphl_gc_add_root(void* slot);
```

Registra um slot de endereço como raiz do GC para preservá-lo durante as coletas.

_Origem: `compiler/src/runtime/gc/gc.c:879`_

### hphl_gc_add_roots_batch

```c
void hphl_gc_add_roots_batch(void* slots[], int n);
```

Registra um conjunto de slots de ponteiros raiz em uma única operação em lote.

_Origem: `compiler/src/runtime/gc/gc.c:902`_

### hphl_gc_alloc_array

```c
void* hphl_gc_alloc_array(size_t nbytes);
```

Função de execução do runtime HP-HL: `hphl_gc_alloc_array`.

_Origem: `compiler/src/runtime/gc/gc.c:2039`_

### hphl_gc_alloc_fast

```c
void* hphl_gc_alloc_fast(size_t nbytes);
```

Função de execução do runtime HP-HL: `hphl_gc_alloc_fast`.

_Origem: `compiler/src/runtime/gc/gc.c:1235`_

### hphl_gc_alloc_slow

```c
void* hphl_gc_alloc_slow(size_t aligned);
```

Função de execução do runtime HP-HL: `hphl_gc_alloc_slow`.

_Origem: `compiler/src/runtime/gc/gc.c:1202`_

### hphl_gc_cards_clear

```c
void hphl_gc_cards_clear(void);
```

Limpa os marcadores da tabela de cartões (card table) do GC geracional.

_Origem: `compiler/src/runtime/gc/gc.c:1430`_

### hphl_gc_cards_scan

```c
void hphl_gc_cards_scan(void);
```

Examina as entradas modificadas da tabela de cartões para rastrear referências entre gerações de objetos.

_Origem: `compiler/src/runtime/gc/gc.c:1463`_

### hphl_gc_cleanup

```c
void hphl_gc_cleanup(void);
```

Encerra o coletor de lixo e desaloca todas as páginas de memória do heap gerenciado.

_Origem: `compiler/src/runtime/gc/gc.c:1126`_

### hphl_gc_cleanup_rem

```c
void hphl_gc_cleanup_rem(void);
```

Limpa as estruturas de dados do conjunto lembrado (remembered set) do coletor geracional.

_Origem: `compiler/src/runtime/gc/gc.c:1524`_

### hphl_gc_collect

```c
void hphl_gc_collect(void);
```

Função de execução do runtime HP-HL: `hphl_gc_collect`.

_Origem: `compiler/src/runtime/gc/gc.c:1867`_

### hphl_gc_disable

```c
void hphl_gc_disable(void);
```

Função de execução do runtime HP-HL: `hphl_gc_disable`.

_Origem: `compiler/src/runtime/gc/gc.c:1855`_

### hphl_gc_enable

```c
void hphl_gc_enable(void);
```

Função de execução do runtime HP-HL: `hphl_gc_enable`.

_Origem: `compiler/src/runtime/gc/gc.c:1861`_

### hphl_gc_frame_pop

```c
void hphl_gc_frame_pop(void);
```

Função de execução do runtime HP-HL: `hphl_gc_frame_pop`.

_Origem: `compiler/src/runtime/gc/gc.c:1088`_

### hphl_gc_frame_push

```c
void hphl_gc_frame_push(void** slots, int n);
```

Função de execução do runtime HP-HL: `hphl_gc_frame_push`.

_Origem: `compiler/src/runtime/gc/gc.c:1073`_

### hphl_gc_free_managed

```c
void hphl_gc_free_managed(void* p);
```

Libera manualmente um bloco de objeto gerenciado, contornando a fase normal de varredura.

_Origem: `compiler/src/runtime/gc/gc.c:2243`_

### hphl_gc_init

```c
void hphl_gc_init(void);
```

Inicializa as estruturas do runtime e as páginas de memória do coletor de lixo.

_Origem: `compiler/src/runtime/gc/gc.c:1099`_

### hphl_gc_is_managed

```c
int hphl_gc_is_managed(void* p);
```

Retorna 1 se o ponteiro pertencer a uma página de heap gerenciada pelo GC, ou 0 caso contrário.

_Origem: `compiler/src/runtime/gc/gc.c:2236`_

### hphl_gc_major

```c
long long hphl_gc_major(void);
```

Executa um ciclo de coleta de lixo maior (full heap) e retorna a quantidade de bytes liberados.

_Origem: `compiler/src/runtime/gc/gc.c:1777`_

### hphl_gc_minor

```c
long long hphl_gc_minor(void);
```

Executa um ciclo de coleta menor (geração jovem / nursery) e retorna a quantidade de bytes liberados.

_Origem: `compiler/src/runtime/gc/gc.c:1622`_

### hphl_gc_pop_roots

```c
void hphl_gc_pop_roots(int n);
```

Remove os `n` slots de ponteiros raiz mais recentes da pilha de raízes da thread.

_Origem: `compiler/src/runtime/gc/gc.c:1062`_

### hphl_gc_pop_roots1

```c
void hphl_gc_pop_roots1(void);
```

Função de execução do runtime HP-HL: `hphl_gc_pop_roots1`.

_Origem: `compiler/src/runtime/gc/gc.c:1000`_

### hphl_gc_pop_roots2

```c
void hphl_gc_pop_roots2(void);
```

Função de execução do runtime HP-HL: `hphl_gc_pop_roots2`.

_Origem: `compiler/src/runtime/gc/gc.c:1005`_

### hphl_gc_pop_roots3

```c
void hphl_gc_pop_roots3(void);
```

Função de execução do runtime HP-HL: `hphl_gc_pop_roots3`.

_Origem: `compiler/src/runtime/gc/gc.c:1011`_

### hphl_gc_pressure

```c
void hphl_gc_pressure(void);
```

Informa pressão de memória ao coletor, podendo disparar um ciclo de coleta preventivo.

_Origem: `compiler/src/runtime/gc/gc.c:1802`_

### hphl_gc_push_root1

```c
void hphl_gc_push_root1(void* s0);
```

Função de execução do runtime HP-HL: `hphl_gc_push_root1`.

_Origem: `compiler/src/runtime/gc/gc.c:975`_

### hphl_gc_push_root2

```c
void hphl_gc_push_root2(void* s0, void* s1);
```

Função de execução do runtime HP-HL: `hphl_gc_push_root2`.

_Origem: `compiler/src/runtime/gc/gc.c:981`_

### hphl_gc_push_root3

```c
void hphl_gc_push_root3(void* s0, void* s1, void* s2);
```

Função de execução do runtime HP-HL: `hphl_gc_push_root3`.

_Origem: `compiler/src/runtime/gc/gc.c:990`_

### hphl_gc_push_stack

```c
void hphl_gc_push_stack(void* lo_addr, void* hi_addr);
```

Registra um intervalo de endereços da pilha de execução para varredura conservadora pelo GC.

_Origem: `compiler/src/runtime/gc/gc.c:618`_

### hphl_gc_register

```c
void hphl_gc_register(void* p);
```

Registra um ponteiro de objeto recém-alocado no pool da geração jovem (nursery).

_Origem: `compiler/src/runtime/gc/gc.c:1283`_

### hphl_gc_register_addrs

```c
void hphl_gc_register_addrs(void* slots[], int n);
```

Função de execução do runtime HP-HL: `hphl_gc_register_addrs`.

_Origem: `compiler/src/runtime/gc/gc.c:1020`_

### hphl_gc_register_old

```c
void hphl_gc_register_old(void* p);
```

Registra um objeto diretamente na geração madura (tenured) do heap.

_Origem: `compiler/src/runtime/gc/gc.c:1296`_

### hphl_gc_register_slots

```c
void hphl_gc_register_slots(const int64_t* offs, void* base, int n);
```

Registra deslocamentos de campos de um objeto contendo ponteiros do GC para rastreamento exato.

_Origem: `compiler/src/runtime/gc/gc.c:964`_

### hphl_gc_remove_root

```c
void hphl_gc_remove_root(void* slot);
```

Remove o registro de um slot de ponteiro raiz do rastreamento do GC.

_Origem: `compiler/src/runtime/gc/gc.c:920`_

### hphl_gc_remove_roots_batch

```c
void hphl_gc_remove_roots_batch(void* slots[], int n);
```

Remove o registro de um lote de slots de ponteiros raiz do rastreamento do GC.

_Origem: `compiler/src/runtime/gc/gc.c:931`_

### hphl_gc_stats_collections

```c
long long hphl_gc_stats_collections(void);
```

Retorna o número acumulado de ciclos de coleta de lixo executados.

_Origem: `compiler/src/runtime/gc/gc.c:815`_

### hphl_gc_stats_freed

```c
long long hphl_gc_stats_freed(void);
```

Retorna o total acumulado de bytes recuperados pelo coletor de lixo.

_Origem: `compiler/src/runtime/gc/gc.c:816`_

### hphl_gc_stats_last_freed

```c
long long hphl_gc_stats_last_freed(void);
```

Retorna a quantidade de bytes recuperados durante o ciclo de coleta mais recente.

_Origem: `compiler/src/runtime/gc/gc.c:818`_

### hphl_gc_stats_max_pause

```c
long long hphl_gc_stats_max_pause(void);
```

Retorna a duração máxima de pausa observada durante ciclos de coleta em microssegundos.

_Origem: `compiler/src/runtime/gc/gc.c:817`_

### hphl_gc_step

```c
int hphl_gc_step(int budget);
```

Executa uma etapa incremental de coleta de lixo dentro do orçamento de trabalho especificado.

_Origem: `compiler/src/runtime/gc/gc.c:557`_

### hphl_gc_sweep

```c
long long hphl_gc_sweep(void);
```

Executa a fase de varredura (sweep) do coletor de lixo, recuperando blocos não marcados.

_Origem: `compiler/src/runtime/gc/gc.c:2115`_

### hphl_gc_unregister

```c
void hphl_gc_unregister(void* p);
```

Remove o ponteiro de um objeto do gerenciamento ativo do coletor de lixo.

_Origem: `compiler/src/runtime/gc/gc.c:1312`_

### hphl_gc_unregister_slots

```c
void hphl_gc_unregister_slots(const int64_t* offs, void* base, int n);
```

Remove o registro dos deslocamentos de campos previamente gravados para rastreamento exato do GC.

_Origem: `compiler/src/runtime/gc/gc.c:1047`_

### hphl_set_class_desc

```c
int hphl_set_class_desc(int size, int nbytes, const unsigned char* bm);
```

Registra uma máscara de bits de descritor de classe definindo quais deslocamentos contêm referências gerenciadas.

_Origem: `compiler/src/runtime/gc/gc.c:245`_

### hphl_shared_alloc

```c
void* hphl_shared_alloc(size_t n);
```

Aloca um objeto de memória compartilhada gerenciado por contagem de referências.

_Origem: `compiler/src/runtime/gc/gc.c:1990`_

### hphl_shared_alloc_pod_copy

```c
void* hphl_shared_alloc_pod_copy(const void* src, size_t n);
```

Função de execução do runtime HP-HL: `hphl_shared_alloc_pod_copy`.

_Origem: `compiler/src/runtime/gc/gc.c:2011`_

### hphl_shared_alloc_typed

```c
void* hphl_shared_alloc_typed(size_t n, int classId);
```

Aloca um objeto de memória compartilhada tipado com o identificador de classe fornecido.

_Origem: `compiler/src/runtime/gc/gc.c:2050`_

### hphl_shared_release

```c
long long hphl_shared_release(void* p);
```

Decrementa a contagem de referências de um objeto compartilhado, liberando-o quando atinge zero.

_Origem: `compiler/src/runtime/gc/gc.c:2079`_

### hphl_shared_retain

```c
void* hphl_shared_retain(void* p);
```

Incrementa a contagem de referências de um objeto compartilhado para impedir sua desalocação.

_Origem: `compiler/src/runtime/gc/gc.c:2074`_

### hphl_str_alloc

```c
void* hphl_str_alloc(size_t n);
```

Aloca um buffer de memória para string rastreado pelo coletor de lixo.

_Origem: `compiler/src/runtime/gc/gc.c:2229`_

### hphl_tc_alloc

```c
void* hphl_tc_alloc(size_t n);
```

Aloca memória a partir do caminho rápido do cache de alocação local da thread (TC).

_Origem: `compiler/src/runtime/gc/gc.c:688`_

### hphl_tc_free

```c
void hphl_tc_free(void* payload, size_t n);
```

Devolve memória ao cache de alocação local da thread.

_Origem: `compiler/src/runtime/gc/gc.c:710`_

### hphl_write_barrier

```c
void hphl_write_barrier(void* old_obj, void* field_addr);
```

Barreira de escrita geracional que atualiza a tabela de cartões ao armazenar referências em objetos existentes.

_Origem: `compiler/src/runtime/gc/gc.c:1477`_

### hphl_write_barrier_slow

```c
void hphl_write_barrier_slow(void* old_obj, void* field_addr);
```

Implementação do caminho lento da barreira de escrita geracional para marcação de cartões.

_Origem: `compiler/src/runtime/gc/gc.c:1501`_

## Subsistema `img`

### hphl_img_blur

```c
void* hphl_img_blur(void* px, long long w, long long h, long long r);
```

Aplica desfoque (blur) com raio `r` a um buffer de pixels e retorna um novo buffer.

_Origem: `compiler/src/runtime/img/img.c:129`_

### hphl_img_flip_h

```c
void* hphl_img_flip_h(void* px, long long w, long long h);
```

Inverte horizontalmente um buffer de pixels e retorna um novo buffer de imagem invertida.

_Origem: `compiler/src/runtime/img/img.c:75`_

### hphl_img_grayscale

```c
void* hphl_img_grayscale(void* px);
```

Converte um buffer de pixels RGB/RGBA para tons de cinza.

_Origem: `compiler/src/runtime/img/img.c:55`_

### hphl_img_png_save

```c
long long hphl_img_png_save(const char* path, void* px, long long w, long long h);
```

Salva um buffer de pixels como arquivo de imagem PNG no caminho especificado.

_Origem: `compiler/src/runtime/img/img.c:186`_

### hphl_img_ppm_load

```c
void* hphl_img_ppm_load(const char* path);
```

Carrega uma imagem a partir de um arquivo PPM para um buffer de pixels recém-alocado.

_Origem: `compiler/src/runtime/img/img.c:280`_

### hphl_img_ppm_save

```c
long long hphl_img_ppm_save(const char* path, void* px, long long w, long long h);
```

Salva um buffer de pixels como arquivo de imagem PPM no caminho especificado.

_Origem: `compiler/src/runtime/img/img.c:158`_

### hphl_img_resize

```c
void* hphl_img_resize(void* px, long long w, long long h, long long nw, long long nh);
```

Redimensiona um buffer de pixels de (w, h) para (nw, nh) usando interpolação bilinear.

_Origem: `compiler/src/runtime/img/img.c:93`_

## Subsistema `mem`

### hphl_mem_alloc

```c
void* hphl_mem_alloc(int64_t size);
```

Aloca `size` bytes de memória bruta não inicializada no heap.

_Origem: `compiler/src/runtime/mem/mem.c:15`_

### hphl_mem_barrier

```c
void hphl_mem_barrier(void);
```

Função de execução do runtime HP-HL: `hphl_mem_barrier`.

_Origem: `compiler/src/runtime/mem/mem.c:188`_

### hphl_mem_copy

```c
void hphl_mem_copy(void* dst, void* src, int64_t n);
```

Copia `n` bytes do buffer de origem para o buffer de destino.

_Origem: `compiler/src/runtime/mem/mem.c:124`_

### hphl_mem_copy_off

```c
void hphl_mem_copy_off(void* dst, int64_t dstOff, void* src, int64_t srcOff, int64_t n);
```

Copia `n` bytes entre buffers de memória com deslocamentos explícitos de origem e destino.

_Origem: `compiler/src/runtime/mem/mem.c:129`_

### hphl_mem_fill

```c
void hphl_mem_fill(void* dst, int64_t byteVal, int64_t n);
```

Preenche `n` bytes da memória de destino com o valor de byte especificado.

_Origem: `compiler/src/runtime/mem/mem.c:135`_

### hphl_mem_free

```c
void hphl_mem_free(void* p);
```

Desaloca um bloco de memória bruta do heap previamente alocado por `hphl_mem_alloc`.

_Origem: `compiler/src/runtime/mem/mem.c:20`_

### hphl_mem_peek_f32

```c
double hphl_mem_peek_f32(void* p, int64_t off);
```

Lê um valor de ponto flutuante de 32 bits da memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:91`_

### hphl_mem_peek_f64

```c
double hphl_mem_peek_f64(void* p, int64_t off);
```

Lê um valor de ponto flutuante de 64 bits da memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:102`_

### hphl_mem_peek_i32

```c
int64_t hphl_mem_peek_i32(void* p, int64_t off);
```

Lê um inteiro com sinal de 32 bits da memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:30`_

### hphl_mem_peek_i64

```c
int64_t hphl_mem_peek_i64(void* p, int64_t off);
```

Lê um inteiro com sinal de 64 bits da memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:53`_

### hphl_mem_peek_ptr

```c
void* hphl_mem_peek_ptr(void* p, int64_t off);
```

Lê um ponteiro da memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:64`_

### hphl_mem_peek_str

```c
char* hphl_mem_peek_str(void* p, int64_t off);
```

Função de execução do runtime HP-HL: `hphl_mem_peek_str`.

_Origem: `compiler/src/runtime/mem/mem.c:74`_

### hphl_mem_peek_u32

```c
int64_t hphl_mem_peek_u32(void* p, int64_t off);
```

Lê um inteiro sem sinal de 32 bits da memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:42`_

### hphl_mem_peek_u8

```c
int64_t hphl_mem_peek_u8(void* p, int64_t off);
```

Função de execução do runtime HP-HL: `hphl_mem_peek_u8`.

_Origem: `compiler/src/runtime/mem/mem.c:118`_

### hphl_mem_peek_volatile_u16

```c
int64_t hphl_mem_peek_volatile_u16(void* p, int64_t off);
```

Função de execução do runtime HP-HL: `hphl_mem_peek_volatile_u16`.

_Origem: `compiler/src/runtime/mem/mem.c:163`_

### hphl_mem_peek_volatile_u32

```c
int64_t hphl_mem_peek_volatile_u32(void* p, int64_t off);
```

Função de execução do runtime HP-HL: `hphl_mem_peek_volatile_u32`.

_Origem: `compiler/src/runtime/mem/mem.c:173`_

### hphl_mem_peek_volatile_u64

```c
int64_t hphl_mem_peek_volatile_u64(void* p, int64_t off);
```

Função de execução do runtime HP-HL: `hphl_mem_peek_volatile_u64`.

_Origem: `compiler/src/runtime/mem/mem.c:183`_

### hphl_mem_peek_volatile_u8

```c
int64_t hphl_mem_peek_volatile_u8(void* p, int64_t off);
```

Função de execução do runtime HP-HL: `hphl_mem_peek_volatile_u8`.

_Origem: `compiler/src/runtime/mem/mem.c:153`_

### hphl_mem_poke_f32

```c
void hphl_mem_poke_f32(void* p, int64_t off, double v);
```

Escreve um valor de ponto flutuante de 32 bits na memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:85`_

### hphl_mem_poke_f64

```c
void hphl_mem_poke_f64(void* p, int64_t off, double v);
```

Escreve um valor de ponto flutuante de 64 bits na memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:97`_

### hphl_mem_poke_i32

```c
void hphl_mem_poke_i32(void* p, int64_t off, int64_t v);
```

Escreve um inteiro com sinal de 32 bits na memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:24`_

### hphl_mem_poke_i64

```c
void hphl_mem_poke_i64(void* p, int64_t off, int64_t v);
```

Escreve um inteiro com sinal de 64 bits na memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:48`_

### hphl_mem_poke_ptr

```c
void hphl_mem_poke_ptr(void* p, int64_t off, void* v);
```

Escreve um ponteiro na memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:59`_

### hphl_mem_poke_u32

```c
void hphl_mem_poke_u32(void* p, int64_t off, int64_t v);
```

Escreve um inteiro sem sinal de 32 bits na memória bruta no deslocamento de bytes especificado.

_Origem: `compiler/src/runtime/mem/mem.c:36`_

### hphl_mem_poke_u8

```c
void hphl_mem_poke_u8(void* p, int64_t off, int64_t v);
```

Função de execução do runtime HP-HL: `hphl_mem_poke_u8`.

_Origem: `compiler/src/runtime/mem/mem.c:112`_

### hphl_mem_poke_volatile_u16

```c
void hphl_mem_poke_volatile_u16(void* p, int64_t off, int64_t v);
```

Função de execução do runtime HP-HL: `hphl_mem_poke_volatile_u16`.

_Origem: `compiler/src/runtime/mem/mem.c:158`_

### hphl_mem_poke_volatile_u32

```c
void hphl_mem_poke_volatile_u32(void* p, int64_t off, int64_t v);
```

Função de execução do runtime HP-HL: `hphl_mem_poke_volatile_u32`.

_Origem: `compiler/src/runtime/mem/mem.c:168`_

### hphl_mem_poke_volatile_u64

```c
void hphl_mem_poke_volatile_u64(void* p, int64_t off, int64_t v);
```

Função de execução do runtime HP-HL: `hphl_mem_poke_volatile_u64`.

_Origem: `compiler/src/runtime/mem/mem.c:178`_

### hphl_mem_poke_volatile_u8

```c
void hphl_mem_poke_volatile_u8(void* p, int64_t off, int64_t v);
```

Função de execução do runtime HP-HL: `hphl_mem_poke_volatile_u8`.

_Origem: `compiler/src/runtime/mem/mem.c:148`_

### hphl_mem_zero

```c
void hphl_mem_zero(void* dst, int64_t n);
```

Zera `n` bytes de memória no buffer de destino.

_Origem: `compiler/src/runtime/mem/mem.c:142`_

## Subsistema `net`

### hphl_accept

```c
int64_t hphl_accept(int64_t s);
```

Aceita uma conexão TCP de entrada em um socket receptor e retorna o descritor do socket cliente.

_Origem: `compiler/src/runtime/net/socket.c:98`_

### hphl_bind

```c
int64_t hphl_bind(int64_t s, int64_t port);
```

Vincula um socket de rede ao número de porta local especificado.

_Origem: `compiler/src/runtime/net/socket.c:70`_

### hphl_close_socket

```c
int64_t hphl_close_socket(int64_t s);
```

Fecha o descritor de um socket de rede aberto e libera os recursos de rede do sistema operacional.

_Origem: `compiler/src/runtime/net/socket.c:123`_

### hphl_connect

```c
int64_t hphl_connect(int64_t s, const char* host, int64_t port);
```

Estabelece uma conexão de cliente TCP com o host remoto e porta especificados.

_Origem: `compiler/src/runtime/net/socket.c:53`_

### hphl_default_gateway

```c
int64_t hphl_default_gateway(char* out_ip, int64_t cap);
```

Função de execução do runtime HP-HL: `hphl_default_gateway`.

_Origem: `compiler/src/runtime/net/socket.c:611`_

### hphl_listen

```c
int64_t hphl_listen(int64_t s, int64_t backlog);
```

Coloca um socket de rede em modo de escuta com a fila de conexões pendentes (backlog) especificada.

_Origem: `compiler/src/runtime/net/socket.c:95`_

### hphl_local_ipv4

```c
int64_t hphl_local_ipv4(char* out_ip, int64_t cap);
```

Função de execução do runtime HP-HL: `hphl_local_ipv4`.

_Origem: `compiler/src/runtime/net/socket.c:544`_

### hphl_net_accept_async

```c
void* hphl_net_accept_async(int64_t s);
```

Função de execução do runtime HP-HL: `hphl_net_accept_async`.

_Origem: `compiler/src/runtime/net/socket.c:1277`_

### hphl_net_accept_async

```c
void* hphl_net_accept_async(int64_t s);
```

Função de execução do runtime HP-HL: `hphl_net_accept_async`.

_Origem: `compiler/src/runtime/net/socket.c:1365`_

### hphl_net_accept_async

```c
void* hphl_net_accept_async(int64_t s);
```

Função de execução do runtime HP-HL: `hphl_net_accept_async`.

_Origem: `compiler/src/runtime/net/socket.c:896`_

### hphl_net_attach_iocp

```c
int64_t hphl_net_attach_iocp(int64_t s);
```

Função de execução do runtime HP-HL: `hphl_net_attach_iocp`.

_Origem: `compiler/src/runtime/net/socket.c:1218`_

### hphl_net_attach_iocp

```c
int64_t hphl_net_attach_iocp(int64_t s);
```

Função de execução do runtime HP-HL: `hphl_net_attach_iocp`.

_Origem: `compiler/src/runtime/net/socket.c:1350`_

### hphl_net_attach_iocp

```c
int64_t hphl_net_attach_iocp(int64_t s);
```

Função de execução do runtime HP-HL: `hphl_net_attach_iocp`.

_Origem: `compiler/src/runtime/net/socket.c:798`_

### hphl_net_connect_async

```c
void* hphl_net_connect_async(int64_t s, const char* host, int64_t port);
```

Função de execução do runtime HP-HL: `hphl_net_connect_async`.

_Origem: `compiler/src/runtime/net/socket.c:1301`_

### hphl_net_connect_async

```c
void* hphl_net_connect_async(int64_t s, const char* host, int64_t port);
```

Função de execução do runtime HP-HL: `hphl_net_connect_async`.

_Origem: `compiler/src/runtime/net/socket.c:1372`_

### hphl_net_connect_async

```c
void* hphl_net_connect_async(int64_t s, const char* host, int64_t port);
```

Função de execução do runtime HP-HL: `hphl_net_connect_async`.

_Origem: `compiler/src/runtime/net/socket.c:957`_

### hphl_net_driver_type

```c
int64_t hphl_net_driver_type(void);
```

Função de execução do runtime HP-HL: `hphl_net_driver_type`.

_Origem: `compiler/src/runtime/net/socket.c:1214`_

### hphl_net_driver_type

```c
int64_t hphl_net_driver_type(void);
```

Função de execução do runtime HP-HL: `hphl_net_driver_type`.

_Origem: `compiler/src/runtime/net/socket.c:1349`_

### hphl_net_driver_type

```c
int64_t hphl_net_driver_type(void);
```

Função de execução do runtime HP-HL: `hphl_net_driver_type`.

_Origem: `compiler/src/runtime/net/socket.c:811`_

### hphl_net_recv_async

```c
void* hphl_net_recv_async(int64_t s, void* buf, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_net_recv_async`.

_Origem: `compiler/src/runtime/net/socket.c:1224`_

### hphl_net_recv_async

```c
void* hphl_net_recv_async(int64_t s, void* buf, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_net_recv_async`.

_Origem: `compiler/src/runtime/net/socket.c:1351`_

### hphl_net_recv_async

```c
void* hphl_net_recv_async(int64_t s, void* buf, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_net_recv_async`.

_Origem: `compiler/src/runtime/net/socket.c:815`_

### hphl_net_send_async

```c
void* hphl_net_send_async(int64_t s, const void* data, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_net_send_async`.

_Origem: `compiler/src/runtime/net/socket.c:1250`_

### hphl_net_send_async

```c
void* hphl_net_send_async(int64_t s, const void* data, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_net_send_async`.

_Origem: `compiler/src/runtime/net/socket.c:1358`_

### hphl_net_send_async

```c
void* hphl_net_send_async(int64_t s, const void* data, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_net_send_async`.

_Origem: `compiler/src/runtime/net/socket.c:846`_

### hphl_net_udp_recv_async

```c
void* hphl_net_udp_recv_async(int64_t s, void* buf, int64_t maxlen, void* fromIp, int64_t cap, void* fromPort);
```

Função de execução do runtime HP-HL: `hphl_net_udp_recv_async`.

_Origem: `compiler/src/runtime/net/socket.c:1024`_

### hphl_net_udp_recv_async

```c
void* hphl_net_udp_recv_async(int64_t s, void* buf, int64_t maxlen, void* fromIp, int64_t cap, void* fromPort);
```

Função de execução do runtime HP-HL: `hphl_net_udp_recv_async`.

_Origem: `compiler/src/runtime/net/socket.c:1309`_

### hphl_net_udp_recv_async

```c
void* hphl_net_udp_recv_async(int64_t s, void* buf, int64_t maxlen, void* fromIp, int64_t cap, void* fromPort);
```

Função de execução do runtime HP-HL: `hphl_net_udp_recv_async`.

_Origem: `compiler/src/runtime/net/socket.c:1379`_

### hphl_net_udp_send_async

```c
void* hphl_net_udp_send_async(int64_t s, const char* ip, int64_t port, const void* data, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_net_udp_send_async`.

_Origem: `compiler/src/runtime/net/socket.c:1061`_

### hphl_net_udp_send_async

```c
void* hphl_net_udp_send_async(int64_t s, const char* ip, int64_t port, const void* data, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_net_udp_send_async`.

_Origem: `compiler/src/runtime/net/socket.c:1338`_

### hphl_net_udp_send_async

```c
void* hphl_net_udp_send_async(int64_t s, const char* ip, int64_t port, const void* data, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_net_udp_send_async`.

_Origem: `compiler/src/runtime/net/socket.c:1386`_

### hphl_random_bytes

```c
int64_t hphl_random_bytes(void* out, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_random_bytes`.

_Origem: `compiler/src/runtime/net/socket.c:490`_

### hphl_recv

```c
char* hphl_recv(int64_t s, int64_t len);
```

Recebe dados de um socket conectado em até `len` bytes para um buffer de string.

_Origem: `compiler/src/runtime/net/socket.c:110`_

### hphl_send

```c
int64_t hphl_send(int64_t s, const char* buf);
```

Envia uma string ou payload de bytes por um socket de rede conectado.

_Origem: `compiler/src/runtime/net/socket.c:102`_

### hphl_socket

```c
int64_t hphl_socket(int64_t af, int64_t type, int64_t proto);
```

Cria um novo socket de rede do sistema operacional com a família de endereços, tipo e protocolo especificados.

_Origem: `compiler/src/runtime/net/socket.c:37`_

### hphl_socket_local_addr

```c
int64_t hphl_socket_local_addr(int64_t s, char* out_ip, int64_t cap, int64_t* out_port);
```

Função de execução do runtime HP-HL: `hphl_socket_local_addr`.

_Origem: `compiler/src/runtime/net/socket.c:513`_

### hphl_socket_set_timeout

```c
int64_t hphl_socket_set_timeout(int64_t s, int64_t ms);
```

Função de execução do runtime HP-HL: `hphl_socket_set_timeout`.

_Origem: `compiler/src/runtime/net/socket.c:137`_

### hphl_tcp_connect_timeout

```c
int64_t hphl_tcp_connect_timeout(int64_t s, const char* host, int64_t port, int64_t ms);
```

Função de execução do runtime HP-HL: `hphl_tcp_connect_timeout`.

_Origem: `compiler/src/runtime/net/socket.c:156`_

### hphl_tcp_recv_bytes

```c
int64_t hphl_tcp_recv_bytes(int64_t s, void* buf, int64_t cap);
```

Função de execução do runtime HP-HL: `hphl_tcp_recv_bytes`.

_Origem: `compiler/src/runtime/net/socket.c:250`_

### hphl_tcp_send_bytes

```c
int64_t hphl_tcp_send_bytes(int64_t s, const void* data, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_tcp_send_bytes`.

_Origem: `compiler/src/runtime/net/socket.c:233`_

### hphl_udp_recv_bytes

```c
int64_t hphl_udp_recv_bytes(int64_t s, char* buf, int64_t maxlen, char* from_ip, int64_t from_ip_cap, int64_t* from_port);
```

Função de execução do runtime HP-HL: `hphl_udp_recv_bytes`.

_Origem: `compiler/src/runtime/net/socket.c:394`_

### hphl_udp_recvfrom

```c
char* hphl_udp_recvfrom(int64_t s, int64_t maxlen);
```

Função de execução do runtime HP-HL: `hphl_udp_recvfrom`.

_Origem: `compiler/src/runtime/net/socket.c:299`_

### hphl_udp_send_bytes

```c
int64_t hphl_udp_send_bytes(int64_t s, const char* ip, int64_t port, const char* data, int64_t len);
```

Função de execução do runtime HP-HL: `hphl_udp_send_bytes`.

_Origem: `compiler/src/runtime/net/socket.c:371`_

### hphl_udp_sendto

```c
int64_t hphl_udp_sendto(int64_t s, const char* ip, int64_t port, const char* data);
```

Função de execução do runtime HP-HL: `hphl_udp_sendto`.

_Origem: `compiler/src/runtime/net/socket.c:277`_

### hphl_udp_set_broadcast

```c
int64_t hphl_udp_set_broadcast(int64_t s);
```

Função de execução do runtime HP-HL: `hphl_udp_set_broadcast`.

_Origem: `compiler/src/runtime/net/socket.c:650`_

### hphl_udp_set_nonblock

```c
int64_t hphl_udp_set_nonblock(int64_t s);
```

Função de execução do runtime HP-HL: `hphl_udp_set_nonblock`.

_Origem: `compiler/src/runtime/net/socket.c:341`_

## Subsistema `rt`

### hphl_latency_avg_ns

```c
int64_t hphl_latency_avg_ns(const char* name);
```

Função de execução do runtime HP-HL: `hphl_latency_avg_ns`.

_Origem: `compiler/src/runtime/rt/latency.c:138`_

### hphl_latency_count

```c
int64_t hphl_latency_count(const char* name);
```

Função de execução do runtime HP-HL: `hphl_latency_count`.

_Origem: `compiler/src/runtime/rt/latency.c:114`_

### hphl_latency_deadlines_exceeded

```c
int64_t hphl_latency_deadlines_exceeded(const char* name);
```

Função de execução do runtime HP-HL: `hphl_latency_deadlines_exceeded`.

_Origem: `compiler/src/runtime/rt/latency.c:146`_

### hphl_latency_max_ns

```c
int64_t hphl_latency_max_ns(const char* name);
```

Função de execução do runtime HP-HL: `hphl_latency_max_ns`.

_Origem: `compiler/src/runtime/rt/latency.c:130`_

### hphl_latency_min_ns

```c
int64_t hphl_latency_min_ns(const char* name);
```

Função de execução do runtime HP-HL: `hphl_latency_min_ns`.

_Origem: `compiler/src/runtime/rt/latency.c:122`_

### hphl_latency_p50_ns

```c
int64_t hphl_latency_p50_ns(const char* name);
```

Função de execução do runtime HP-HL: `hphl_latency_p50_ns`.

_Origem: `compiler/src/runtime/rt/latency.c:181`_

### hphl_latency_p90_ns

```c
int64_t hphl_latency_p90_ns(const char* name);
```

Função de execução do runtime HP-HL: `hphl_latency_p90_ns`.

_Origem: `compiler/src/runtime/rt/latency.c:185`_

### hphl_latency_p99_ns

```c
int64_t hphl_latency_p99_ns(const char* name);
```

Função de execução do runtime HP-HL: `hphl_latency_p99_ns`.

_Origem: `compiler/src/runtime/rt/latency.c:189`_

### hphl_latency_record

```c
int64_t hphl_latency_record(const char* name, int64_t start_ns);
```

Função de execução do runtime HP-HL: `hphl_latency_record`.

_Origem: `compiler/src/runtime/rt/latency.c:86`_

### hphl_latency_reset

```c
void hphl_latency_reset(const char* name);
```

Função de execução do runtime HP-HL: `hphl_latency_reset`.

_Origem: `compiler/src/runtime/rt/latency.c:193`_

### hphl_latency_set_deadline

```c
void hphl_latency_set_deadline(const char* name, int64_t deadline_ns);
```

Função de execução do runtime HP-HL: `hphl_latency_set_deadline`.

_Origem: `compiler/src/runtime/rt/latency.c:107`_

### hphl_latency_start

```c
int64_t hphl_latency_start(void);
```

Função de execução do runtime HP-HL: `hphl_latency_start`.

_Origem: `compiler/src/runtime/rt/latency.c:82`_

## Subsistema `strings`

### hphl_ceil

```c
double hphl_ceil(double v);
```

Retorna o menor valor inteiro que não seja menor do que o número de ponto flutuante fornecido (teto).

_Origem: `compiler/src/runtime/strings/strings.c:189`_

### hphl_e

```c
double hphl_e(void);
```

Retorna a constante matemática de Euler e (aprox. 2.718281828459045).

_Origem: `compiler/src/runtime/strings/strings.c:187`_

### hphl_floor

```c
double hphl_floor(double v);
```

Retorna o maior valor inteiro que não seja maior do que o número de ponto flutuante fornecido (piso).

_Origem: `compiler/src/runtime/strings/strings.c:188`_

### hphl_fmod

```c
double hphl_fmod(double a, double b);
```

Calcula o resto da divisão de ponto flutuante entre a e b.

_Origem: `compiler/src/runtime/strings/strings.c:191`_

### hphl_is_numeric

```c
int64_t hphl_is_numeric(const char* s);
```

Retorna 1 se a string for composta exclusivamente por dígitos numéricos decimais, ou 0 caso contrário.

_Origem: `compiler/src/runtime/strings/strings.c:56`_

### hphl_max_i64

```c
int64_t hphl_max_i64(int64_t a, int64_t b);
```

Retorna o maior entre dois inteiros com sinal de 64 bits.

_Origem: `compiler/src/runtime/strings/strings.c:185`_

### hphl_min_i64

```c
int64_t hphl_min_i64(int64_t a, int64_t b);
```

Retorna o menor entre dois inteiros com sinal de 64 bits.

_Origem: `compiler/src/runtime/strings/strings.c:184`_

### hphl_parse_f64

```c
double hphl_parse_f64(const char* s);
```

Converte uma string terminada em nulo em um número de ponto flutuante de 64 bits.

_Origem: `compiler/src/runtime/strings/strings.c:51`_

### hphl_parse_int

```c
int64_t hphl_parse_int(const char* s);
```

Converte uma string terminada em nulo em um inteiro com sinal de 64 bits.

_Origem: `compiler/src/runtime/strings/strings.c:39`_

### hphl_pi

```c
double hphl_pi(void);
```

Retorna a constante matemática Pi (aprox. 3.141592653589793).

_Origem: `compiler/src/runtime/strings/strings.c:186`_

### hphl_round

```c
double hphl_round(double v);
```

Arredonda um valor de ponto flutuante para o inteiro mais próximo.

_Origem: `compiler/src/runtime/strings/strings.c:190`_

### hphl_split

```c
void* hphl_split(const char* s, const char* sep);
```

Divide uma string em uma lista dinâmica de substrings separadas pelo delimitador especificado.

_Origem: `compiler/src/runtime/strings/strings.c:6`_

### hphl_sqrt

```c
double hphl_sqrt(double v);
```

Calcula a raiz quadrada de um número de ponto flutuante.

_Origem: `compiler/src/runtime/strings/strings.c:193`_

### hphl_str_assign

```c
void hphl_str_assign(char** dst, const char* src);
```

Função de execução do runtime HP-HL: `hphl_str_assign`.

_Origem: `compiler/src/runtime/strings/strings.c:73`_

### hphl_str_char_at

```c
char* hphl_str_char_at(const char* s, int64_t i);
```

Retorna uma string de um único caractere contendo o caractere no índice `i`.

_Origem: `compiler/src/runtime/strings/strings.c:101`_

### hphl_str_char_index

```c
int64_t hphl_str_char_index(const char* s, int64_t i);
```

Retorna o índice de bytes correspondente ao índice de caracteres `i` em uma string UTF-8.

_Origem: `compiler/src/runtime/strings/strings.c:112`_

### hphl_str_chr

```c
char* hphl_str_chr(int64_t c);
```

Converte um ponto de código Unicode/ASCII inteiro em uma string de caractere único.

_Origem: `compiler/src/runtime/strings/strings.c:125`_

### hphl_str_concat

```c
char* hphl_str_concat(const char* a, const char* b);
```

Concatena duas strings e retorna uma nova string combinada.

_Origem: `compiler/src/runtime/strings/strings.c:253`_

### hphl_str_contains

```c
int64_t hphl_str_contains(const char* s, const char* needle);
```

Retorna 1 se a substring for encontrada dentro da string de origem, ou 0 caso contrário.

_Origem: `compiler/src/runtime/strings/strings.c:145`_

### hphl_str_down

```c
char* hphl_str_down(const char* s);
```

Retorna uma cópia da string com todos os caracteres convertidos para minúsculas.

_Origem: `compiler/src/runtime/strings/strings.c:167`_

### hphl_str_ends

```c
int64_t hphl_str_ends(const char* s, const char* suf);
```

Retorna 1 se a string terminar com o sufixo especificado, ou 0 caso contrário.

_Origem: `compiler/src/runtime/strings/strings.c:153`_

### hphl_str_format

```c
char* hphl_str_format(const char* fmt, const char* arg);
```

Formata uma string utilizando um especificador de formato estilo printf e argumento de texto.

_Origem: `compiler/src/runtime/strings/strings.c:300`_

### hphl_str_format_float

```c
char* hphl_str_format_float(const char* fmt, double v);
```

Formata um número de ponto flutuante de 64 bits utilizando o especificador de formato fornecido.

_Origem: `compiler/src/runtime/strings/strings.c:324`_

### hphl_str_format_int

```c
char* hphl_str_format_int(const char* fmt, int64_t v);
```

Formata um número inteiro com sinal de 64 bits utilizando o especificador de formato fornecido.

_Origem: `compiler/src/runtime/strings/strings.c:320`_

### hphl_str_free

```c
void hphl_str_free(char* s);
```

Desaloca um buffer de string alocado.

_Origem: `compiler/src/runtime/strings/strings.c:246`_

### hphl_str_from_bool

```c
char* hphl_str_from_bool(int b);
```

Converte um valor booleano em sua representação em texto ('true' ou 'false').

_Origem: `compiler/src/runtime/strings/strings.c:227`_

### hphl_str_from_char

```c
char* hphl_str_from_char(int c);
```

Converte um código de caractere em uma string de um único caractere.

_Origem: `compiler/src/runtime/strings/strings.c:236`_

### hphl_str_from_float

```c
char* hphl_str_from_float(double v);
```

Converte um número de ponto flutuante em sua representação decimal em texto.

_Origem: `compiler/src/runtime/strings/strings.c:217`_

### hphl_str_from_int

```c
char* hphl_str_from_int(long long v);
```

Converte um inteiro com sinal de 64 bits em sua representação decimal em texto.

_Origem: `compiler/src/runtime/strings/strings.c:197`_

### hphl_str_from_uint

```c
char* hphl_str_from_uint(unsigned long long v);
```

Converte um inteiro sem sinal de 64 bits em sua representação decimal em texto.

_Origem: `compiler/src/runtime/strings/strings.c:207`_

### hphl_str_index_of

```c
int64_t hphl_str_index_of(const char* s, const char* needle);
```

Retorna o índice de base 0 da primeira ocorrência da substring, ou -1 caso não encontrada.

_Origem: `compiler/src/runtime/strings/strings.c:95`_

### hphl_str_last_index_of

```c
int64_t hphl_str_last_index_of(const char* s, const char* needle);
```

Retorna o índice de base 0 da última ocorrência da substring, ou -1 caso não encontrada.

_Origem: `compiler/src/runtime/strings/strings.c:134`_

### hphl_str_len

```c
int64_t hphl_str_len(const char* s);
```

Retorna o comprimento da string em caracteres (ou bytes para ASCII).

_Origem: `compiler/src/runtime/strings/strings.c:65`_

### hphl_str_ord

```c
int64_t hphl_str_ord(const char* s);
```

Retorna o código do primeiro caractere da string.

_Origem: `compiler/src/runtime/strings/strings.c:119`_

### hphl_str_ord_at

```c
int64_t hphl_str_ord_at(const char* s, int64_t i);
```

Retorna o código do caractere no índice especificado na string.

_Origem: `compiler/src/runtime/strings/strings.c:122`_

### hphl_str_pad_left

```c
char* hphl_str_pad_left(const char* s, int64_t n, const char* fill);
```

Preenche a string à esquerda com a string de preenchimento até atingir o comprimento `n`.

_Origem: `compiler/src/runtime/strings/strings.c:269`_

### hphl_str_pad_right

```c
char* hphl_str_pad_right(const char* s, int64_t n, const char* fill);
```

Preenche a string à direita com a string de preenchimento até atingir o comprimento `n`.

_Origem: `compiler/src/runtime/strings/strings.c:284`_

### hphl_str_starts

```c
int64_t hphl_str_starts(const char* s, const char* pre);
```

Retorna 1 se a string iniciar com o prefixo especificado, ou 0 caso contrário.

_Origem: `compiler/src/runtime/strings/strings.c:149`_

### hphl_str_sub

```c
char* hphl_str_sub(const char* s, int64_t start, int64_t n);
```

Retorna uma substring iniciando no índice `start` com comprimento `n`.

_Origem: `compiler/src/runtime/strings/strings.c:83`_

### hphl_str_trim

```c
char* hphl_str_trim(const char* s);
```

Retorna uma cópia da string sem espaços em branco no início e no final.

_Origem: `compiler/src/runtime/strings/strings.c:175`_

### hphl_str_up

```c
char* hphl_str_up(const char* s);
```

Retorna uma cópia da string com todos os caracteres convertidos para maiúsculas.

_Origem: `compiler/src/runtime/strings/strings.c:159`_

## Subsistema `tensor`

### hphl_tensor_add_bias_f64

```c
void hphl_tensor_add_bias_f64(const double* a, const double* bias, double* c, int64_t m, int64_t n);
```

Função de execução do runtime HP-HL: `hphl_tensor_add_bias_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:168`_

### hphl_tensor_add_f64

```c
void hphl_tensor_add_f64(const double* a, const double* b, double* c, int64_t n);
```

Função de execução do runtime HP-HL: `hphl_tensor_add_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:108`_

### hphl_tensor_alloc

```c
void* hphl_tensor_alloc(size_t nbytes);
```

Função de execução do runtime HP-HL: `hphl_tensor_alloc`.

_Origem: `compiler/src/runtime/tensor/tensor.c:13`_

### hphl_tensor_conv2d_f64

```c
void hphl_tensor_conv2d_f64(const double* in, const double* k, double* out, int64_t in_h, int64_t in_w, int64_t k_h, int64_t k_w);
```

Função de execução do runtime HP-HL: `hphl_tensor_conv2d_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:290`_

### hphl_tensor_free

```c
void hphl_tensor_free(void* ptr);
```

Função de execução do runtime HP-HL: `hphl_tensor_free`.

_Origem: `compiler/src/runtime/tensor/tensor.c:25`_

### hphl_tensor_gelu_f64

```c
void hphl_tensor_gelu_f64(const double* a, double* c, int64_t n);
```

Função de execução do runtime HP-HL: `hphl_tensor_gelu_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:279`_

### hphl_tensor_layernorm_f64

```c
void hphl_tensor_layernorm_f64(const double* a, const double* gamma, const double* beta, double* c, int64_t m, int64_t n, double eps);
```

Função de execução do runtime HP-HL: `hphl_tensor_layernorm_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:250`_

### hphl_tensor_matmul_f32

```c
void hphl_tensor_matmul_f32(const float* a, const float* b, float* c, int64_t m, int64_t k, int64_t n);
```

Função de execução do runtime HP-HL: `hphl_tensor_matmul_f32`.

_Origem: `compiler/src/runtime/tensor/tensor.c:40`_

### hphl_tensor_matmul_f64

```c
void hphl_tensor_matmul_f64(const double* a, const double* b, double* c, int64_t m, int64_t k, int64_t n);
```

Função de execução do runtime HP-HL: `hphl_tensor_matmul_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:74`_

### hphl_tensor_maxpool2d_f64

```c
void hphl_tensor_maxpool2d_f64(const double* in, double* out, int64_t in_h, int64_t in_w, int64_t pool_size);
```

Função de execução do runtime HP-HL: `hphl_tensor_maxpool2d_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:310`_

### hphl_tensor_mul_f64

```c
void hphl_tensor_mul_f64(const double* a, const double* b, double* c, int64_t n);
```

Função de execução do runtime HP-HL: `hphl_tensor_mul_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:138`_

### hphl_tensor_rmsnorm_f64

```c
void hphl_tensor_rmsnorm_f64(const double* a, const double* weight, double* c, int64_t m, int64_t n, double eps);
```

Função de execução do runtime HP-HL: `hphl_tensor_rmsnorm_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:229`_

### hphl_tensor_scale_f64

```c
void hphl_tensor_scale_f64(const double* a, double scalar, double* c, int64_t n);
```

Função de execução do runtime HP-HL: `hphl_tensor_scale_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:153`_

### hphl_tensor_softmax_f64

```c
void hphl_tensor_softmax_f64(const double* a, double* c, int64_t m, int64_t n);
```

Função de execução do runtime HP-HL: `hphl_tensor_softmax_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:204`_

### hphl_tensor_sub_f64

```c
void hphl_tensor_sub_f64(const double* a, const double* b, double* c, int64_t n);
```

Função de execução do runtime HP-HL: `hphl_tensor_sub_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:123`_

### hphl_tensor_transpose_f64

```c
void hphl_tensor_transpose_f64(const double* a, double* c, int64_t m, int64_t n);
```

Função de execução do runtime HP-HL: `hphl_tensor_transpose_f64`.

_Origem: `compiler/src/runtime/tensor/tensor.c:187`_
