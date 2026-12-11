package com.nx.android.core.di

import com.nx.android.core.common.Clock
import com.nx.android.core.common.SystemClock
import com.nx.android.core.storage.AppPaths
import com.nx.android.data.Gamespec
import com.nx.android.data.ModStore
import com.nx.android.data.PrefsStore
import dagger.Module
import dagger.Provides
import dagger.hilt.InstallIn
import dagger.hilt.components.SingletonComponent
import javax.inject.Singleton
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.CoroutineDispatcher

@Module
@InstallIn(SingletonComponent::class)
object CoreModule {
    @Provides
    @Singleton
    fun provideClock(clock: SystemClock): Clock = clock

    @Provides
    @Singleton
    fun provideGamespecPresence(paths: AppPaths): Gamespec.Presence = Gamespec.Presence(paths.nxHome)

    /** 模组库的工厂：prefs 是壳，mods 目录按 title ID 分家（data/Mods.kt） */
    @Provides
    @Singleton
    fun provideModStoreFactory(prefs: PrefsStore, paths: AppPaths): (@JvmSuppressWildcards (String) -> ModStore?) =
        { titleId -> ModStore(prefs, titleId, paths.mods) }

    @Provides
    @IoDispatcher
    fun provideIoDispatcher(): CoroutineDispatcher = Dispatchers.IO

    @Provides
    @DefaultDispatcher
    fun provideDefaultDispatcher(): CoroutineDispatcher = Dispatchers.Default

    @Provides
    @Singleton
    @ApplicationCoroutineScope
    fun provideApplicationScope(): CoroutineScope =
        CoroutineScope(SupervisorJob() + Dispatchers.IO)
}
