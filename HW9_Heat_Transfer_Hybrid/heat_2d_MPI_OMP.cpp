// 2-D temperature Example with Synchronous/Blocking
// MPI_Ssend/MPI_Recv Routines + OpenMP Hybrid Parallelism
// C++ MPI Binding Version

/*
To compile on the Picocluster System:
   mpic++ heat_2d_MPI_OMP.cpp -o heat_2d_MPI_OMP -fopenmp

To execute on the Picocluster System:
   run_script_hyb heat_2d_MPI_OMP_test.sh
*/

#include <stdlib.h>
#include <iostream>
#include <iomanip>
#include <mpi.h>
#include <omp.h>

// Global Constants
const int ROOM_TEMP = 20;       // temperature everywhere except the fireplace
const int FIREPLACE_TEMP = 100; // temperature at upper/right boundary

int n;                // number of non boundary condition rows in problem
int num_iterations;   // number of successive iterations before terminating

int numprocs, rank;   // number of MPI processes and process ID
int down_pr;          // logical down processor
int up_pr;            // logical up processor

int active_rows_on_proc;  // number of non boundary condition/ghost
                          // point rows on MPI process
int total_rows_on_proc;   // total number of rows on MPI process
                          // including boundary condition/ghost
                          // point rows

int total_cols;           // total number of columns including
                          // boundary condition columns

double *temp;             // pointer to MPI process local temperature
                          // array row-ordered storage

// Old style macro to give the illusion of 2D memory
#define Temp(x,y) temp[(x)*total_cols+y]

// routine to initialize the temperature vector and the temperature at the
// boundary
void init_temp(void) {
    const int fireplace_start = 0.3 * (double) n;
    const int fireplace_end = 0.7 * (double) n;

    // Set leftmost boundary condition on process 0
    for (int row = 0; row < total_rows_on_proc; row++) {
        for (int col = 0; col < total_cols; col++) {
            if (rank == 0 && row == 0) {
                if (col <= fireplace_start || col > fireplace_end) {
                    Temp(row, col) = ROOM_TEMP;
                }
                else {
                    Temp(row, col) = FIREPLACE_TEMP;
                }
            }
            else {
                Temp(row, col) = ROOM_TEMP;
            }
        }
    }
}

// main compute/communication region -- allows for temperature diffusion
// to occur one iteration at a time until the specified number of
// iterations has been performed
//
// Section 1: Nearest-neighbor ghost point reconciliation using synchronous
//            blocking communication (MPI_Ssend / MPI_Recv)
//
// Section 2: Local Computation Phase -- stenciled computation
//                                       using ghost points
void compute_temp() {
    MPI::Status status;
    #define Temp_buf(x,y) temp_buf[(x)*total_cols+y]
    double *temp_buf = new double[total_rows_on_proc * total_cols];

    // Single OpenMP parallel region launched once for all iterations
    #pragma omp parallel default(shared) shared(temp, temp_buf, active_rows_on_proc, total_cols, num_iterations, rank, up_pr, down_pr) private(status)
    {
        for (int i = 0; i < num_iterations; i++) {
            // Begin of communication phase, Section 1 (Even-Ssend-First / Odd-Recv-First)
            // Executed by a single thread per MPI process
            #pragma omp single
            {
                if (active_rows_on_proc > 0) {
                    if (rank % 2 == 0) {
                        // 1. Synchronous Send ghost point row to upward adjacent MPI process (rank+1)
                        MPI::COMM_WORLD.Ssend(&temp[active_rows_on_proc * total_cols],
                             total_cols, MPI::DOUBLE, up_pr, 123);
                        // 2. Synchronous Send ghost point row to downward adjacent MPI process (rank-1)
                        MPI::COMM_WORLD.Ssend(&temp[total_cols], total_cols, MPI::DOUBLE,
                             down_pr, 123);

                        // 3. Receive ghost point row from upward adjacent MPI process (rank+1)
                        MPI::COMM_WORLD.Recv(&temp[(active_rows_on_proc + 1) * total_cols],
                             total_cols, MPI::DOUBLE, up_pr, MPI_ANY_TAG, status);
                        // 4. Receive ghost point row from downward adjacent MPI process (rank-1)
                        MPI::COMM_WORLD.Recv(&temp[0], total_cols, MPI::DOUBLE, down_pr,
                             MPI_ANY_TAG, status);
                    }
                    else {
                        // 1. Receive ghost point row from upward adjacent MPI process (rank+1)
                        MPI::COMM_WORLD.Recv(&temp[(active_rows_on_proc + 1) * total_cols],
                             total_cols, MPI::DOUBLE, up_pr, MPI_ANY_TAG, status);
                        // 2. Receive ghost point row from downward adjacent MPI process (rank-1)
                        MPI::COMM_WORLD.Recv(&temp[0], total_cols, MPI::DOUBLE, down_pr,
                             MPI_ANY_TAG, status);

                        // 3. Synchronous Send ghost point row to upward adjacent MPI process (rank+1)
                        MPI::COMM_WORLD.Ssend(&temp[active_rows_on_proc * total_cols],
                             total_cols, MPI::DOUBLE, up_pr, 123);
                        // 4. Synchronous Send ghost point row to downward adjacent MPI process (rank-1)
                        MPI::COMM_WORLD.Ssend(&temp[total_cols], total_cols, MPI::DOUBLE,
                             down_pr, 123);
                    }
                }
            }
            // Implicit barrier at end of #pragma omp single guarantees ghost rows
            // are updated before any thread reads them in Section 2

            // Start local stenciled computation phase, Section 2
            // Row-ordered strip partitioning: max rows per thread <= ceil(active_rows_on_proc / num_threads)
            // Entire rows are assigned to the same thread
            #pragma omp for schedule(static)
            for (int j = 1; j <= active_rows_on_proc; j++) {
                for (int k = 1; k <= total_cols - 2; k++) {
                    Temp_buf(j, k) = 0.25 * (Temp(j - 1, k) + Temp(j + 1, k) +
                            Temp(j, k - 1) + Temp(j, k + 1));
                }
            }
            // Implicit barrier at end of #pragma omp for prevents write-after-read hazards

            #pragma omp for schedule(static)
            for (int j = 1; j <= active_rows_on_proc; j++) {
                for (int k = 1; k <= total_cols - 2; k++) {
                    Temp(j, k) = Temp_buf(j, k);
                }
            }
            // Implicit barrier at end of #pragma omp for ensures temp is fully updated
            // before the next iteration's MPI communication starts
            // End computation phase, Section 2
        }
    }

    delete[] temp_buf;
}

// routine to display temperature values at each point including the
// boundary points
void print_temp(void) {
    char flg;
    MPI::Status status;

    if (rank != 0) {
        MPI::COMM_WORLD.Recv(&flg, 1, MPI::CHAR, down_pr, MPI_ANY_TAG, status);
    }
    else {
        std::cout << "Temperature Matrix Including Boundary Points" << std::endl;
        for (int col = 0; col < total_cols; col++) {
            std::cout << std::setw(5) << Temp(0, col) << " ";
        }
        std::cout << std::endl << std::flush;
    }

    for (int row = 1; row <= active_rows_on_proc; row++) {
        for (int col = 0; col < total_cols; col++) {
            std::cout << std::setw(5) << Temp(row, col) << " ";
        }
        std::cout << std::endl;
    }
    std::cout << std::flush;

    if (rank != numprocs - 1) {
        MPI::COMM_WORLD.Send(&flg, 1, MPI::CHAR, up_pr, 123);
        if (rank == 0) {
            MPI::COMM_WORLD.Recv(&flg, 1, MPI::CHAR, numprocs - 1, MPI_ANY_TAG, status);
        }
    }
    else {
        for (int col = 0; col < total_cols; col++) {
            std::cout << std::setw(5) << Temp(active_rows_on_proc + 1, col) << " ";
        }
        std::cout << std::endl << std::flush;
        MPI::COMM_WORLD.Send(&flg, 1, MPI::CHAR, 0, 123);
    }
}

// Routine that performs a simple 64 integer checksum
// of the binary contents of the final Temp array
unsigned long long int checksum(void) {
    MPI::Status status;
    unsigned long long int *num_ptr, sum = 0;
    double num;
    num_ptr = (unsigned long long int *) &num;

    if (rank != 0) {
        MPI::COMM_WORLD.Recv(&sum, sizeof(double), MPI::CHAR, down_pr, MPI_ANY_TAG, status);
    }
    else {
        for (int col = 0; col < total_cols; col++) {
            num = Temp(0, col);
            sum += (*num_ptr);
        }
    }

    for (int row = 1; row <= active_rows_on_proc; row++) {
        for (int col = 0; col < total_cols; col++) {
            num = Temp(row, col);
            sum += (*num_ptr);
        }
    }

    if (rank != numprocs - 1) {
        MPI::COMM_WORLD.Send(&sum, sizeof(double), MPI::CHAR, up_pr, 123);
        if (rank == 0) {
            MPI::COMM_WORLD.Recv(&sum, sizeof(double), MPI::CHAR, numprocs - 1, MPI_ANY_TAG, status);
        }
    }
    else {
        for (int col = 0; col < total_cols; col++) {
            num = Temp(active_rows_on_proc + 1, col);
            sum += (*num_ptr);
        }
        MPI::COMM_WORLD.Send(&sum, sizeof(double), MPI::CHAR, 0, 123);
    }
    return sum;
}

void print_usage_instructions(char *command) {
    std::cout << "Usage: mpiexec " << command <<
        " [Dim n = num row/cols square matrices] [Number Iterations] " <<
        "<x>" << std::endl <<
        "   where optional argument x = " << std::endl <<
        "       H suppress output -- print n,runtime and" << std::endl <<
        "                            checksum in human readable format" << std::endl <<
        "       S suppress output -- print checkSum" << std::endl <<
        "       C suppress output -- print n,runtime" << std::endl <<
        "                            in CSV format" << std::endl <<
        "       G suppress output -- print n,runtime" << std::endl <<
        "                            in gnuplot format" << std::endl << std::flush;
}

int main(int argc, char *argv[]) {
    // Initialize MPI with thread support for OpenMP hybrid execution
    int provided;
    MPI_Init_thread(&argc, &argv, MPI_THREAD_FUNNELED, &provided);
    rank = MPI::COMM_WORLD.Get_rank();
    numprocs = MPI::COMM_WORLD.Get_size();

    if (argc != 3 && argc != 4) {
        if (rank == 0) {
            print_usage_instructions(argv[0]);
        }
        MPI::Finalize();
        exit(0);
    }

    n = atoi(argv[1]);
    num_iterations = atoi(argv[2]);

    up_pr = rank + 1;
    if (up_pr >= numprocs) { up_pr = MPI_PROC_NULL; }

    down_pr = rank - 1;
    if (down_pr < 0) { down_pr = MPI_PROC_NULL; }

    // If numprocs > n, ranks >= n get 0 active rows; set their neighbors to MPI_PROC_NULL
    // so active ranks do not hang waiting on inactive ranks
    if (n < numprocs) {
        if (rank >= n) {
            up_pr = MPI_PROC_NULL;
            down_pr = MPI_PROC_NULL;
        }
        else if (rank == n - 1) {
            up_pr = MPI_PROC_NULL;
        }
    }

    active_rows_on_proc = n / numprocs;
    if (rank < n % numprocs) {
        active_rows_on_proc++;
    }

    total_rows_on_proc = active_rows_on_proc + 2;
    total_cols = n + 2;

    temp = new double[total_rows_on_proc * total_cols];

    init_temp();

    MPI::COMM_WORLD.Barrier();
    double time = MPI_Wtime();

    compute_temp();

    time = MPI_Wtime() - time;

    double parallel_time;
    MPI::COMM_WORLD.Reduce(&time, &parallel_time, 1, MPI::DOUBLE, MPI::MAX, 0);

    if (argc != 4) {
        print_temp();
        unsigned long long int ck_sum = checksum();
        if (rank == 0) {
            std::cout << "Execution Time = " << parallel_time << " Seconds"
                << std::endl;
            std::cout << "64 bit Checksum = " << ck_sum << std::endl;
        }
    }

    if (argc == 4) {
        if (*argv[3] == 'G') {
            if (rank == 0) {
                std::cout << n << " " << parallel_time << std::endl;
            }
        }
        else if (*argv[3] == 'C') {
            if (rank == 0) {
                std::cout << n << "," << parallel_time << std::endl;
            }
        }
        else if (*argv[3] == 'S') {
            unsigned long long int ck_sum = checksum();
            if (rank == 0) {
                std::cout << "64 bit Checksum = " << ck_sum << std::endl;
            }
        }
        else if (*argv[3] == 'H') {
            unsigned long long int ck_sum = checksum();
            if (rank == 0) {
                std::cout << "Number of active data points =" << n << std::endl;
                std::cout << "Execution Time = " << parallel_time << " Seconds"
                          << std::endl;
                std::cout << "64 bit Checksum = " << ck_sum << std::endl;
            }
        }
    }

    delete[] temp;

    MPI::Finalize();
    return 0;
}
