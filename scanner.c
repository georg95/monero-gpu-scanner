// MacOS: gcc scanner.c -framework OpenCL -o scanner
// Linux: gcc scanner.c -lOpenCL -o scanner

// ./scanner <viewkey*8%%L hex = 32 bytes> <pubspendkey y, x = 64 bytes>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <math.h>

#define CL_TARGET_OPENCL_VERSION 200

#if defined(__APPLE__) || defined(__MACOSX)
#include <OpenCL/cl.h>
#else
#include <CL/cl.h>
#endif

const char *FILE_TX_KEYS = "data/tx_pub_keys.bin";
const char *FILE_OUT_KEYS = "data/out_keys.bin";
const char *FILE_VOUT_COUNTS = "data/vout_counts.bin";
const char *FILE_TAGS = "data/tags.bin";

#define BATCH_TX_COUNT 131072 
#define MAX_OUTPUTS_PER_BATCH (BATCH_TX_COUNT * 50) // TODO reduce memory footprint, dynamically adjust BATCH_TX_COUNT
#define INVERSE_BATCH_SIZE 16

#define LEN 32
#define KEY_LEN 64 

char *read_source(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long s = ftell(f);
    rewind(f);
    char *buf = malloc(s + 1);
    fread(buf, 1, s, f);
    buf[s] = 0;
    fclose(f);
    if (size) *size = s;
    return buf;
}

static void hex_to_bytes(const char *hex, unsigned char *out, int len) {
    for (int i = 0; i < len; i++) sscanf(hex + 2*i, "%2hhx", &out[i]);
}

int main(int argc, char *argv[]) {
    const char *viewkey_hex = argv[1];
    const char *pubspendkey_hex = argv[2];

    if (argc != 3) {
        // TODO accept raw viewkey and pubspendkey
        printf("Usage: %s <viewkey*8%%L hex = 32 bytes> <pubspendkey y, x = 64 bytes>\n", argv[0]);
        return 1;
    }
    if (strlen(viewkey_hex) != LEN * 2) {
        printf("Error: view key must be %d hex characters\n", LEN * 2);
        return 1;
    }
    if (strlen(pubspendkey_hex) != KEY_LEN * 2) {
        printf("Error: pub spend key must be %d hex characters\n", KEY_LEN * 2);
        return 1;
    }

    unsigned char view_key[LEN];
    unsigned char pubspendkey[KEY_LEN];
    hex_to_bytes(viewkey_hex, view_key, LEN);
    hex_to_bytes(pubspendkey_hex, pubspendkey, KEY_LEN);

    // 2. OPEN FILES
    FILE *f_tx = fopen(FILE_TX_KEYS, "rb");
    FILE *f_out = fopen(FILE_OUT_KEYS, "rb");
    FILE *f_cnt = fopen(FILE_VOUT_COUNTS, "rb");
    FILE *f_tags = fopen(FILE_TAGS, "rb");

    if (!f_tx || !f_out || !f_cnt || !f_tags) {
        printf("Error: Could not open input files.\n");
        return 1;
    }

    // Get total file size of counts to know when to stop
    fseek(f_cnt, 0, SEEK_END);
    size_t total_count_bytes = ftell(f_cnt);
    rewind(f_cnt);
    size_t total_txs_global = total_count_bytes / 4;
    printf("Total Transactions to process: %zu\n", total_txs_global);

    // 3. ALLOCATE HOST MEMORY (Reuseable Buffers)
    uint32_t *h_counts = malloc(BATCH_TX_COUNT * sizeof(uint32_t));
    unsigned char *h_tx_keys = malloc(BATCH_TX_COUNT * 64);
    unsigned char *h_out_keys = malloc(MAX_OUTPUTS_PER_BATCH * 32);
    unsigned char *h_tags = malloc(MAX_OUTPUTS_PER_BATCH * 2);
    int32_t *h_tx_indices = malloc(MAX_OUTPUTS_PER_BATCH * sizeof(int32_t));
    int32_t *h_vout_indices = malloc(MAX_OUTPUTS_PER_BATCH * sizeof(int32_t));
    unsigned char *h_results = malloc(MAX_OUTPUTS_PER_BATCH);

    if (!h_counts || !h_tx_keys || !h_out_keys || !h_tx_indices) {
        printf("Error: Failed to allocate host memory.\n");
        return 1;
    }

    // 4. OPENCL SETUP
    cl_platform_id platform; cl_device_id device; cl_context ctx; cl_command_queue q;
    cl_program prog; cl_kernel kernel_check_outputs, kernel_tx_pubkey, kernel_batch_inverse; cl_int err;
    struct timespec start, end;

    clGetPlatformIDs(1, &platform, NULL);
    clGetDeviceIDs(platform, CL_DEVICE_TYPE_GPU, 1, &device, NULL);
    ctx = clCreateContext(NULL, 1, &device, NULL, NULL, &err);
    q = clCreateCommandQueue(ctx, device, CL_QUEUE_PROFILING_ENABLE, &err);
    if (err != CL_SUCCESS) { printf("OpenCL Init Error: %d\n", err); return 1; }

    // Compile Program
    size_t src_size;
    char *src = read_source("monero.cl", &src_size);
    if (!src) return 1;
    prog = clCreateProgramWithSource(ctx, 1, (const char **)&src, &src_size, &err); free(src);
    err = clBuildProgram(prog, 1, &device, NULL, NULL, NULL);
    if (err != CL_SUCCESS) {
        size_t sizeLog;
		clGetProgramBuildInfo(prog, device, CL_PROGRAM_BUILD_LOG, 0, NULL, &sizeLog);
		char * const szLog = malloc(sizeLog);
		clGetProgramBuildInfo(prog, device, CL_PROGRAM_BUILD_LOG, sizeLog, szLog, NULL);
        printf("Build Error:\n%s\n", szLog);
        free(szLog);
        return 1;
    }
    kernel_tx_pubkey = clCreateKernel(prog, "pubkey_step1_calculate", &err);
    kernel_batch_inverse = clCreateKernel(prog, "pubkey_step2_pack_batched", &err);
    kernel_check_outputs = clCreateKernel(prog, "check_monero_output", &err);

    printf("Precompute ed25519 table... ");
    clock_gettime(CLOCK_MONOTONIC, &start);
    size_t table_entries = 16 * 32768;
    size_t table_bytes = table_entries * 96;
    cl_kernel kern_precompute = clCreateKernel(prog, "ed25519_precompute_base_w16_niels", &err);
    cl_mem precompute_table = clCreateBuffer(ctx, CL_MEM_READ_WRITE, table_bytes, NULL, &err);
    clSetKernelArg(kern_precompute, 0, sizeof(cl_mem), &precompute_table);
    cl_event prec_event;
    clEnqueueNDRangeKernel(q, kern_precompute, 1, NULL, &table_entries, NULL, 0, NULL, &prec_event);
    clWaitForEvents(1, &prec_event);
    clock_gettime(CLOCK_MONOTONIC, &end);
    double precompute_time = (end.tv_sec - start.tv_sec) * 1000.0 + (end.tv_nsec - start.tv_nsec) / 1000000.0;
    printf("%.1fms\n", precompute_time);

    // 5. CREATE GPU BUFFERS (Max Capacity)
    // We create them once with CL_MEM_READ_ONLY (no copy yet)
    cl_mem d_view_key     = clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, LEN, view_key, &err);
    cl_mem d_spend_key    = clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, KEY_LEN, pubspendkey, &err);
    
    // Dynamic buffers (sized for batch)
    cl_mem d_tx_pub_keys  = clCreateBuffer(ctx, CL_MEM_READ_ONLY, BATCH_TX_COUNT * 64, NULL, &err);
    cl_mem d_D_bytes      = clCreateBuffer(ctx, CL_MEM_READ_WRITE, BATCH_TX_COUNT * 32, NULL, &err);

    cl_mem d_D_bytes_x      = clCreateBuffer(ctx, CL_MEM_READ_WRITE, BATCH_TX_COUNT * 32, NULL, &err);
    cl_mem d_D_bytes_y      = clCreateBuffer(ctx, CL_MEM_READ_WRITE, BATCH_TX_COUNT * 32, NULL, &err);
    cl_mem d_D_bytes_z      = clCreateBuffer(ctx, CL_MEM_READ_WRITE, BATCH_TX_COUNT * 32, NULL, &err);
    
    cl_mem d_out_keys     = clCreateBuffer(ctx, CL_MEM_READ_ONLY, MAX_OUTPUTS_PER_BATCH * 32, NULL, &err);
    cl_mem d_tx_indices   = clCreateBuffer(ctx, CL_MEM_READ_ONLY, MAX_OUTPUTS_PER_BATCH * sizeof(int32_t), NULL, &err);
    cl_mem d_vout_indices = clCreateBuffer(ctx, CL_MEM_READ_ONLY, MAX_OUTPUTS_PER_BATCH * sizeof(int32_t), NULL, &err);
    cl_mem d_tags         = clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, MAX_OUTPUTS_PER_BATCH * 2, NULL, &err);
    cl_mem d_results      = clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, MAX_OUTPUTS_PER_BATCH, NULL, &err);

    // Set Static Kernel Args
    clSetKernelArg(kernel_tx_pubkey, 0, sizeof(cl_mem), &d_view_key);
    clSetKernelArg(kernel_tx_pubkey, 1, sizeof(cl_mem), &d_tx_pub_keys);
    clSetKernelArg(kernel_tx_pubkey, 2, sizeof(cl_mem), &d_D_bytes_x);
    clSetKernelArg(kernel_tx_pubkey, 3, sizeof(cl_mem), &d_D_bytes_y);
    clSetKernelArg(kernel_tx_pubkey, 4, sizeof(cl_mem), &d_D_bytes_z);

    clSetKernelArg(kernel_batch_inverse, 0, sizeof(cl_mem), &d_D_bytes_x);
    clSetKernelArg(kernel_batch_inverse, 1, sizeof(cl_mem), &d_D_bytes_y);
    clSetKernelArg(kernel_batch_inverse, 2, sizeof(cl_mem), &d_D_bytes_z);
    clSetKernelArg(kernel_batch_inverse, 3, sizeof(cl_mem), &d_D_bytes);

    clSetKernelArg(kernel_check_outputs, 0, sizeof(cl_mem), &d_D_bytes);
    clSetKernelArg(kernel_check_outputs, 1, sizeof(cl_mem), &d_tx_indices);
    clSetKernelArg(kernel_check_outputs, 2, sizeof(cl_mem), &d_vout_indices);
    clSetKernelArg(kernel_check_outputs, 3, sizeof(cl_mem), &d_spend_key);
    clSetKernelArg(kernel_check_outputs, 4, sizeof(cl_mem), &d_out_keys);
    clSetKernelArg(kernel_check_outputs, 5, sizeof(cl_mem), &precompute_table);
    clSetKernelArg(kernel_check_outputs, 6, sizeof(cl_mem), &d_tags);
    clSetKernelArg(kernel_check_outputs, 7, sizeof(cl_mem), &d_results);

    // 6. PROCESSING LOOP
    size_t global_tx_offset = 0;
    size_t processed_tx = 0;
    int batch_id = 0;
    int total_gpu_time = 0;

    while (processed_tx < total_txs_global) {
        clock_gettime(CLOCK_MONOTONIC, &start);
        batch_id++;
        
        // A. Read Counts
        // Determine how many txs to read this time (might be less than batch size at end of file)
        size_t tx_to_read = BATCH_TX_COUNT;
        if (processed_tx + tx_to_read > total_txs_global) {
            tx_to_read = total_txs_global - processed_tx;
        }

        size_t read_cnt = fread(h_counts, sizeof(uint32_t), tx_to_read, f_cnt);
        if (read_cnt != tx_to_read) break; // Should not happen

        // B. Calculate Output Size & Flatten Indices
        uint32_t total_outputs_batch = 0;
        uint32_t current_out_idx = 0;

        // Sum counts and verify size
        for (size_t i = 0; i < tx_to_read; i++) {
            total_outputs_batch += h_counts[i];
        }

        if (total_outputs_batch > MAX_OUTPUTS_PER_BATCH) {
            printf("Error: Batch %d has too many outputs (%u). Increase MAX_OUTPUTS_PER_BATCH.\n", batch_id, total_outputs_batch);
            break;
        }

        // Generate Index Maps
        for (size_t i = 0; i < tx_to_read; i++) {
            uint32_t vouts = h_counts[i];
            for (uint32_t v = 0; v < vouts; v++) {
                h_tx_indices[current_out_idx] = i; // Local index within batch
                h_vout_indices[current_out_idx] = v;
                current_out_idx++;
            }
        }

        // C. Read Keys
        fread(h_tx_keys, 64, tx_to_read, f_tx);
        fread(h_out_keys, 32, total_outputs_batch, f_out);
        fread(h_tags, 2, total_outputs_batch, f_tags);

        // D. Write to GPU
        // We only write the exact amount of data needed for this batch
        clock_gettime(CLOCK_MONOTONIC, &end);
        double read_time = (end.tv_sec - start.tv_sec) * 1000.0 + (end.tv_nsec - start.tv_nsec) / 1000000.0;
        clock_gettime(CLOCK_MONOTONIC, &start);
        clEnqueueWriteBuffer(q, d_tx_pub_keys, CL_FALSE, 0, tx_to_read * 64, h_tx_keys, 0, NULL, NULL);
        clEnqueueWriteBuffer(q, d_out_keys, CL_FALSE, 0, total_outputs_batch * 32, h_out_keys, 0, NULL, NULL);
        clEnqueueWriteBuffer(q, d_tx_indices, CL_FALSE, 0, total_outputs_batch * 4, h_tx_indices, 0, NULL, NULL);
        clEnqueueWriteBuffer(q, d_vout_indices, CL_FALSE, 0, total_outputs_batch * 4, h_vout_indices, 0, NULL, NULL);
        clEnqueueWriteBuffer(q, d_tags, CL_FALSE, 0, total_outputs_batch * 2, h_tags, 0, NULL, NULL);
        
        // Clear results buffer (important!)
        // Although we write over it, resetting ensures no ghost data
        // Actually, we can just write 0s or rely on the kernel to overwrite if we were reading R/W, 
        // but here the kernel writes 0 or 1. Let's memset host and write it to be safe/clean.
        memset(h_results, 0, total_outputs_batch);
        clEnqueueWriteBuffer(q, d_results, CL_FALSE, 0, total_outputs_batch, h_results, 0, NULL, NULL);

        // E. Run Kernels
        size_t tx_pubkey_count = tx_to_read;
        // if tx_to_read % INVERSE_BATCH_SIZE != 0, then batch inversion might generate trash, as some Z coords will be 0 or trash
        // TODO fix it
        size_t inverse_batches = ceil(tx_to_read / INVERSE_BATCH_SIZE);
        size_t outputs_count = total_outputs_batch;
        clEnqueueNDRangeKernel(q, kernel_tx_pubkey, 1, NULL, &tx_pubkey_count, NULL, 0, NULL, NULL);
        clEnqueueNDRangeKernel(q, kernel_batch_inverse, 1, NULL, &inverse_batches, NULL, 0, NULL, NULL);
        clEnqueueNDRangeKernel(q, kernel_check_outputs, 1, NULL, &outputs_count, NULL, 0, NULL, NULL);

        // F. Read Results
        clock_gettime(CLOCK_MONOTONIC, &end);
        double prepare_kernel_time = (end.tv_sec - start.tv_sec) * 1000.0 + (end.tv_nsec - start.tv_nsec) / 1000000.0;
        clock_gettime(CLOCK_MONOTONIC, &start);
        clEnqueueReadBuffer(q, d_results, CL_TRUE, 0, total_outputs_batch, h_results, 0, NULL, NULL);
        clock_gettime(CLOCK_MONOTONIC, &end);
        double gpu_time = (end.tv_sec - start.tv_sec) * 1000.0 + (end.tv_nsec - start.tv_nsec) / 1000000.0;
        // G. Scan for hits
        int hits_in_batch = 0;
        for (uint32_t i = 0; i < total_outputs_batch; i++) {
            if (h_results[i] != 0) {
                uint32_t local_tx = h_tx_indices[i];
                uint32_t vout = h_vout_indices[i];
                size_t real_global_tx = global_tx_offset + local_tx;
                printf("\r\x1b[2K🪙 | tx index(glob): %zu, batch: %u, vout: %u\n", real_global_tx, local_tx, vout);
                hits_in_batch++;
            }
        }

        // Update Progress
        processed_tx += tx_to_read;
        global_tx_offset += tx_to_read;
        int txSpeed = tx_to_read * 1000 / gpu_time;
        total_gpu_time += gpu_time;
        
        printf("\rBatch %d | size: %u | Txs: %zu / %zu | Time: %.1fms (read_time), %.1fms (prepare), %.1fms (gpu) | %d tx/s", 
            batch_id, total_outputs_batch, processed_tx, total_txs_global, read_time, prepare_kernel_time, gpu_time, txSpeed);
        fflush(stdout);
    }
    int avgSpeed = total_txs_global * 1000 / total_gpu_time;

    printf("\r\x1b[2KDone. average speed: %d tx/s\n", avgSpeed);

    // Cleanup
    free(h_counts); free(h_tx_keys); free(h_out_keys);
    free(h_tx_indices); free(h_vout_indices); free(h_results);
    fclose(f_tx); fclose(f_out); fclose(f_cnt); fclose(f_tags);
    clReleaseMemObject(d_view_key); clReleaseMemObject(d_spend_key);
    clReleaseMemObject(d_tx_pub_keys); clReleaseMemObject(d_D_bytes);
    clReleaseMemObject(d_out_keys); clReleaseMemObject(d_tx_indices); clReleaseMemObject(d_tags);
    clReleaseMemObject(d_vout_indices); clReleaseMemObject(d_results); clReleaseMemObject(precompute_table);
    clReleaseMemObject(d_D_bytes_x); clReleaseMemObject(d_D_bytes_y); clReleaseMemObject(d_D_bytes_z);
    clReleaseKernel(kernel_tx_pubkey); clReleaseKernel(kernel_batch_inverse); clReleaseKernel(kernel_check_outputs);
    clReleaseProgram(prog); clReleaseCommandQueue(q); clReleaseContext(ctx);
    return 0;
}