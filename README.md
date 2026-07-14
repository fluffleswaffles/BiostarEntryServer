# bioentry-controller

обертка над апи biostar с поддержкой УРВ и занесением биометрии из базы

**ВНИМАНИЕ**: аутентификация по ключу будет иметь device_id/2. это сделано для понимания кто ходит по ключу, а кто по пальцу.

для более подробного ознакомления с API создана коллекция в [postman (ТЫК)](https://dark-satellite-5628797.postman.co/workspace/Waldo-Schaeffer's-Workspace~f295df62-e7d0-4dcb-841b-23a76d72f7cb/collection/49869063-bea39fab-13f0-40d2-b78a-9c459e1ed611?action=share&source=copy-link&creator=49869063)

## Зависимости

- drogon
- trantor
- jsoncpp
- openssl (ssl, crypto)
- libpqxx
- libpq (PostgreSQL)
- libjpeg
- pthread
- dl
- BS_SDK_V2

`Ubuntu`/`Debian`:

```
sudo apt install -y build-essential cmake pkg-config
sudo apt install -y libpq-dev libpqxx-dev
sudo apt install -y libssl-dev
sudo apt install -y libjpeg-dev
sudo apt install -y libjsoncpp-dev
git clone https://github.com/drogonframework/drogon.git
cd drogon
git submodule update --init --recursive
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
sudo make install
```

`Fedora`/`RHEL`/`CentOs`:

```
sudo dnf install -y gcc-c++ cmake pkg-config make
sudo dnf install -y postgresql-devel libpqxx-devel
sudo dnf install -y openssl-devel
sudo dnf install -y libjpeg-turbo-devel
sudo dnf install -y jsoncpp-devel
git clone https://github.com/drogonframework/drogon.git
cd drogon
git submodule update --init --recursive
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
sudo make install
```

SDK Biostar скачиваем ручками [отсюда](https://download.supremainc.com/download-center/pages/prod-resource.asp) и раскидываем по папкам `include`

## Сборка

```
mkdir build&&cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make
```

бинарник будет валяться: `build/bin/BioEntryController`

К бинарнику обязательно положить `.so` либу Biostar иначе не будет запускаться