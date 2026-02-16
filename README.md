# Monero gpu wallet scanner

Fast monero wallet sync demo with power of GPU

Includes test data from monero blockchain 2023-10-20 - 2023-11-17


## Run on MacOS:
```sh
git clone https://github.com/georg95/monero-gpu-scanner
cd monero-gpu-scanner
gcc scanner.c -framework OpenCL -o scanner
./scanner c875d9cad64196cdea754008d2cbbf6e2f2a55a8401286e4336bef9b461f2a03 2fe2f4de346ab4c14954fdbda6503a3edc191d687198d39336e9a65c1b68914b08e655705076c300dcca953d1c752db65cb8a0ba22e8f99a7ade8962cc555f5c
```

## Run on Linux:
```sh
git clone https://github.com/georg95/monero-gpu-scanner
cd monero-gpu-scanner
gcc scanner.c -lOpenCL -o scanner
./scanner c875d9cad64196cdea754008d2cbbf6e2f2a55a8401286e4336bef9b461f2a03 2fe2f4de346ab4c14954fdbda6503a3edc191d687198d39336e9a65c1b68914b08e655705076c300dcca953d1c752db65cb8a0ba22e8f99a7ade8962cc555f5c
```


Test keys derived from seed phrase `abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about`
